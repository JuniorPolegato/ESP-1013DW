module i2c_rtc_master_sr #(
    parameter integer CLK_HZ  = 50_000_000,
    parameter integer Q_TICKS = 33           // 33 -> 378.8 kHz (t_LOW = 1.32 us), 125 -> 100.0 kHz
)(
    input  wire clk,        // P128, 50 MHz
    inout  wire scl_pin,    // P1 -> ESP32-C3 GPIO 5
    inout  wire sda_pin,    // P2 -> ESP32-C3 GPIO 6
    output reg  cal = 1'b0  // P94 debug toggle on each 0.5 s read+echo cycle
);
    localparam [6:0] RTC_ADDR    = 7'h68;
    localparam [7:0] ECHO_REG    = 8'h20;
    localparam integer TICKS_05S = CLK_HZ / 2;         // 25,000,000 @ 50 MHz
    localparam integer TICKS_GAP = CLK_HZ / 20_000;    // 50 us gap before echo write

    // Open-drain outputs
    reg scl_oe = 1'b0;
    reg sda_oe = 1'b0;
    assign scl_pin = scl_oe ? 1'b0 : 1'bz;
    assign sda_pin = sda_oe ? 1'b0 : 1'bz;

    // 3-FF input synchronizers
    reg [2:0] scl_s = 3'b111, sda_s = 3'b111;
    always @(posedge clk) begin
        scl_s <= {scl_s[1:0], scl_pin};
        sda_s <= {sda_s[1:0], sda_pin};
    end
    wire scl_in = scl_s[2];
    wire sda_in = sda_s[2];

    // 0.5 s and 10.0 s (20 x 0.5 s) schedulers
    reg [25:0] timer_05s    = 26'd0;
    reg [4:0]  half_sec_cnt = 5'd0;
    reg        req_read     = 1'b0;
    reg        req_write    = 1'b0;

    // Command handshake signals (single-driver discipline)
    localparam [2:0]
        OP_NONE    = 3'd0,
        OP_START   = 3'd1,   // Handles both initial START (S) and Repeated START (Sr)
        OP_STOP    = 3'd2,
        OP_TX_BYTE = 3'd3,
        OP_RX_BYTE = 3'd4;

    // Driven ONLY by high-level m_state FSM:
    reg        op_start    = 1'b0;
    reg [2:0]  op_cmd      = OP_NONE;
    reg [7:0]  op_tx       = 8'd0;
    reg        op_send_nak = 1'b0;

    // Driven ONLY by low-level I2C byte/condition engine:
    reg [2:0]  active_cmd  = OP_NONE;
    reg [2:0]  op_phase    = 3'd0;
    reg [3:0]  op_bit      = 4'd0;
    reg [15:0] op_cnt      = 16'd0;
    reg [7:0]  op_rx       = 8'd0;
    reg        op_ack_ok   = 1'b0;
    reg        op_done     = 1'b0;

    // Low-level I2C byte/condition engine
    always @(posedge clk) begin
        op_done <= 1'b0;

        if (active_cmd == OP_NONE) begin
            op_phase <= 3'd0;
            op_bit   <= 4'd0;
            op_cnt   <= 16'd0;
            if (op_start) begin
                active_cmd <= op_cmd;
            end
        end else begin
            case (active_cmd)
                // 4-phase START / Repeated START (Sr):
                // Phase 0: Release SDA HIGH while SCL remains LOW (avoids false STOP)
                // Phase 1: Release SCL HIGH and wait t_SU;STA (honors clock stretching)
                // Phase 2: Pull SDA LOW while SCL is HIGH and wait t_HD;STA
                // Phase 3: Pull SCL LOW to begin clocking address bits
                OP_START: begin
                    case (op_phase)
                        3'd0: begin
                            sda_oe <= 1'b0;
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                        3'd1: begin
                            scl_oe <= 1'b0;
                            if (scl_in) begin
                                if (op_cnt >= Q_TICKS - 1) begin
                                    op_cnt   <= 16'd0;
                                    op_phase <= 3'd2;
                                end else op_cnt <= op_cnt + 16'd1;
                            end
                        end
                        3'd2: begin
                            sda_oe <= 1'b1; // SDA falls while SCL is high (S / Sr)
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd3;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                        default: begin
                            scl_oe <= 1'b1; // Pull SCL low
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt     <= 16'd0;
                                active_cmd <= OP_NONE;
                                op_done    <= 1'b1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                    endcase
                end

                OP_STOP: begin
                    case (op_phase)
                        3'd0: begin
                            sda_oe <= 1'b1;
                            scl_oe <= 1'b1;
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                        3'd1: begin
                            scl_oe <= 1'b0; // Release SCL high
                            if (scl_in) begin
                                if (op_cnt >= Q_TICKS - 1) begin
                                    op_cnt   <= 16'd0;
                                    op_phase <= 3'd2;
                                end else op_cnt <= op_cnt + 16'd1;
                            end
                        end
                        default: begin
                            sda_oe <= 1'b0; // SDA rises while SCL is high (STOP)
                            if (op_cnt >= (2 * Q_TICKS) - 1) begin
                                op_cnt     <= 16'd0;
                                active_cmd <= OP_NONE;
                                op_done    <= 1'b1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                    endcase
                end

                OP_TX_BYTE: begin
                    case (op_phase)
                        3'd0: begin
                            scl_oe <= 1'b1;
                            if (op_bit < 4'd8)
                                sda_oe <= ~op_tx[7 - op_bit[2:0]];
                            else
                                sda_oe <= 1'b0; // Release SDA for slave ACK
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                        3'd1: begin
                            scl_oe <= 1'b0; // Release SCL (honors clock stretching)
                            if (scl_in) begin
                                if (op_cnt == Q_TICKS - 1 && op_bit == 4'd8)
                                    op_ack_ok <= ~sda_in;
                                if (op_cnt >= (2 * Q_TICKS) - 1) begin
                                    op_cnt   <= 16'd0;
                                    op_phase <= 3'd2;
                                end else op_cnt <= op_cnt + 16'd1;
                            end
                        end
                        default: begin
                            scl_oe <= 1'b1;
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd0;
                                if (op_bit == 4'd8) begin
                                    op_bit     <= 4'd0;
                                    active_cmd <= OP_NONE;
                                    op_done    <= 1'b1;
                                end else begin
                                    op_bit <= op_bit + 4'd1;
                                end
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                    endcase
                end

                OP_RX_BYTE: begin
                    case (op_phase)
                        3'd0: begin
                            scl_oe <= 1'b1;
                            if (op_bit < 4'd8)
                                sda_oe <= 1'b0;
                            else
                                sda_oe <= ~op_send_nak; // 0 = ACK, 1 = NACK
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd1;
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                        3'd1: begin
                            scl_oe <= 1'b0;
                            if (scl_in) begin
                                if (op_cnt == Q_TICKS - 1 && op_bit < 4'd8)
                                    op_rx <= {op_rx[6:0], sda_in};
                                if (op_cnt >= (2 * Q_TICKS) - 1) begin
                                    op_cnt   <= 16'd0;
                                    op_phase <= 3'd2;
                                end else op_cnt <= op_cnt + 16'd1;
                            end
                        end
                        default: begin
                            scl_oe <= 1'b1;
                            if (op_cnt >= Q_TICKS - 1) begin
                                op_cnt   <= 16'd0;
                                op_phase <= 3'd0;
                                if (op_bit == 4'd8) begin
                                    op_bit     <= 4'd0;
                                    active_cmd <= OP_NONE;
                                    op_done    <= 1'b1;
                                end else begin
                                    op_bit <= op_bit + 4'd1;
                                end
                            end else op_cnt <= op_cnt + 16'd1;
                        end
                    endcase
                end

                default: active_cmd <= OP_NONE;
            endcase
        end
    end

    // High-level RTC write (10 s) and Repeated-Start read + echo (0.5 s) FSM
    localparam [4:0]
        M_IDLE       = 5'd0,
        M_WR_START   = 5'd1,
        M_WR_ADDR    = 5'd2,
        M_WR_REG     = 5'd3,
        M_WR_DATA    = 5'd4,
        M_WR_STOP    = 5'd5,
        M_RD_START   = 5'd6,
        M_RD_ADDR_W  = 5'd7,
        M_RD_REG     = 5'd8,
        M_RD_SR      = 5'd9,
        M_RD_ADDR_R  = 5'd10,
        M_RD_DATA    = 5'd11,
        M_RD_STOP    = 5'd12,
        M_ECHO_GAP   = 5'd13,
        M_ECHO_START = 5'd14,
        M_ECHO_ADDR  = 5'd15,
        M_ECHO_REG   = 5'd16,
        M_ECHO_DATA  = 5'd17,
        M_ECHO_STOP  = 5'd18;

    reg [4:0]  m_state  = M_IDLE;
    reg [2:0]  byte_idx = 3'd0;
    reg [15:0] gap_cnt  = 16'd0;
    reg        ts_sel   = 1'b0;

    // Captured RTC BCD registers (0x00..0x06)
    reg [7:0] rtc_regs [0:6];

    // Two alternating test BCD timestamps sent every 10 s:
    // ts_sel=0 -> 20:15:00 on 28/11/2026 (dow=6)
    // ts_sel=1 -> 21:30:45 on 28/11/2026 (dow=6)
    function [7:0] get_write_bcd(input sel, input [2:0] idx);
        begin
            case ({sel, idx})
                4'b0_000: get_write_bcd = 8'h00; // sec
                4'b0_001: get_write_bcd = 8'h15; // min
                4'b0_010: get_write_bcd = 8'h20; // hour
                4'b0_011: get_write_bcd = 8'h06; // dow
                4'b0_100: get_write_bcd = 8'h28; // date
                4'b0_101: get_write_bcd = 8'h11; // month
                4'b0_110: get_write_bcd = 8'h26; // year
                4'b1_000: get_write_bcd = 8'h45; // sec
                4'b1_001: get_write_bcd = 8'h30; // min
                4'b1_010: get_write_bcd = 8'h21; // hour
                4'b1_011: get_write_bcd = 8'h06; // dow
                4'b1_100: get_write_bcd = 8'h28; // date
                4'b1_101: get_write_bcd = 8'h11; // month
                default:  get_write_bcd = 8'h26; // year
            endcase
        end
    endfunction

    always @(posedge clk) begin
        op_start <= 1'b0;

        // Periodic timer tick (every 0.5 s)
        if (timer_05s == TICKS_05S - 1) begin
            timer_05s <= 26'd0;
            req_read  <= 1'b1;
            if (half_sec_cnt == 5'd19) begin
                half_sec_cnt <= 5'd0;
                req_write    <= 1'b1; // Every 10.0 s
            end else begin
                half_sec_cnt <= half_sec_cnt + 5'd1;
            end
        end else begin
            timer_05s <= timer_05s + 26'd1;
        end

        case (m_state)
            M_IDLE: begin
                if (req_write) begin
                    req_write <= 1'b0;
                    op_cmd    <= OP_START;
                    op_start  <= 1'b1;
                    m_state   <= M_WR_START;
                end else if (req_read) begin
                    req_read <= 1'b0;
                    op_cmd   <= OP_START;
                    op_start <= 1'b1;
                    m_state  <= M_RD_START;
                end
            end

            // --- 10.0 s Write New Date/Time to 0x00..0x06 ---
            M_WR_START: if (op_done) begin
                op_tx    <= {RTC_ADDR, 1'b0};
                op_cmd   <= OP_TX_BYTE;
                op_start <= 1'b1;
                m_state  <= M_WR_ADDR;
            end
            M_WR_ADDR: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_WR_STOP;
                end else begin
                    op_tx    <= 8'h00;
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                    m_state  <= M_WR_REG;
                end
            end
            M_WR_REG: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_WR_STOP;
                end else begin
                    byte_idx <= 3'd0;
                    op_tx    <= get_write_bcd(ts_sel, 3'd0);
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                    m_state  <= M_WR_DATA;
                end
            end
            M_WR_DATA: if (op_done) begin
                if (!op_ack_ok || byte_idx == 3'd6) begin
                    ts_sel   <= ~ts_sel;
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_WR_STOP;
                end else begin
                    byte_idx <= byte_idx + 3'd1;
                    op_tx    <= get_write_bcd(ts_sel, byte_idx + 3'd1);
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                end
            end
            M_WR_STOP: if (op_done) begin
                m_state <= M_IDLE;
            end

            // --- 0.5 s DS3231 Repeated-Start Read: S 0x68 W [00] Sr 0x68 R [7B] P ---
            M_RD_START: if (op_done) begin
                op_tx    <= {RTC_ADDR, 1'b0};
                op_cmd   <= OP_TX_BYTE;
                op_start <= 1'b1;
                m_state  <= M_RD_ADDR_W;
            end
            M_RD_ADDR_W: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_RD_STOP;
                end else begin
                    op_tx    <= 8'h00;
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                    m_state  <= M_RD_REG;
                end
            end
            M_RD_REG: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_RD_STOP;
                end else begin
                    // Issue Repeated START (Sr) directly without STOP
                    op_cmd   <= OP_START;
                    op_start <= 1'b1;
                    m_state  <= M_RD_SR;
                end
            end
            M_RD_SR: if (op_done) begin
                op_tx    <= {RTC_ADDR, 1'b1};
                op_cmd   <= OP_TX_BYTE;
                op_start <= 1'b1;
                m_state  <= M_RD_ADDR_R;
            end
            M_RD_ADDR_R: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_RD_STOP;
                end else begin
                    byte_idx    <= 3'd0;
                    op_send_nak <= 1'b0;
                    op_cmd      <= OP_RX_BYTE;
                    op_start    <= 1'b1;
                    m_state     <= M_RD_DATA;
                end
            end
            M_RD_DATA: if (op_done) begin
                rtc_regs[byte_idx] <= op_rx;
                if (byte_idx == 3'd6) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_RD_STOP;
                end else begin
                    byte_idx    <= byte_idx + 3'd1;
                    op_send_nak <= (byte_idx == 3'd5); // NACK on 7th byte (idx 6)
                    op_cmd      <= OP_RX_BYTE;
                    op_start    <= 1'b1;
                end
            end
            M_RD_STOP: if (op_done) begin
                gap_cnt <= 16'd0;
                m_state <= M_ECHO_GAP;
            end

            // --- 0.5 s Echo Captured Date/Time Back to ESP32-C3 (Reg 0x20) ---
            M_ECHO_GAP: begin
                if (gap_cnt >= TICKS_GAP - 1) begin
                    op_cmd   <= OP_START;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_START;
                end else gap_cnt <= gap_cnt + 16'd1;
            end
            M_ECHO_START: if (op_done) begin
                op_tx    <= {RTC_ADDR, 1'b0};
                op_cmd   <= OP_TX_BYTE;
                op_start <= 1'b1;
                m_state  <= M_ECHO_ADDR;
            end
            M_ECHO_ADDR: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_STOP;
                end else begin
                    op_tx    <= ECHO_REG;
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_REG;
                end
            end
            M_ECHO_REG: if (op_done) begin
                if (!op_ack_ok) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_STOP;
                end else begin
                    byte_idx <= 3'd0;
                    op_tx    <= rtc_regs[0];
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_DATA;
                end
            end
            M_ECHO_DATA: if (op_done) begin
                if (!op_ack_ok || byte_idx == 3'd6) begin
                    op_cmd   <= OP_STOP;
                    op_start <= 1'b1;
                    m_state  <= M_ECHO_STOP;
                end else begin
                    byte_idx <= byte_idx + 3'd1;
                    op_tx    <= rtc_regs[byte_idx + 3'd1];
                    op_cmd   <= OP_TX_BYTE;
                    op_start <= 1'b1;
                end
            end
            M_ECHO_STOP: if (op_done) begin
                cal     <= ~cal; // Toggle P94 after each read+echo cycle
                m_state <= M_IDLE;
            end

            default: m_state <= M_IDLE;
        endcase
    end
endmodule