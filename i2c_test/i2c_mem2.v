module i2c_mem (
    input  wire clk,      // P128, 50 MHz
    input  wire scl_pin,  // P1
    inout  wire sda_pin   // P2
);
    localparam [6:0] ADDR = 7'h42;
    localparam IDLE=0, RXADDR=1, ACK=2, WRITE=3, READ=4, MACK=5;

    // 4-tap (80 ns @ 50 MHz) digital glitch filter for SCL and SDA
    reg [3:0] scl_pipe = 4'b1111, sda_pipe = 4'b1111;
    reg scl_f = 1'b1, sda_f = 1'b1;
    reg scl_d = 1'b1, sda_d = 1'b1;

    always @(posedge clk) begin
        scl_pipe <= {scl_pipe[2:0], scl_pin};
        sda_pipe <= {sda_pipe[2:0], sda_pin};

        if (&scl_pipe)       scl_f <= 1'b1;
        else if (~|scl_pipe) scl_f <= 1'b0;

        if (&sda_pipe)       sda_f <= 1'b1;
        else if (~|sda_pipe) sda_f <= 1'b0;

        scl_d <= scl_f;
        sda_d <= sda_f;
    end

    wire scl_rise = ~scl_d &  scl_f;
    wire scl_fall =  scl_d & ~scl_f;
    wire start    =  scl_f &  scl_d &  sda_d & ~sda_f;
    wire stop     =  scl_f &  scl_d & ~sda_d &  sda_f;

    // Fake 32 KiB "memory" with registered output to remove critical path
    reg  [14:0] ptr   = 15'd0;
    wire [15:0] x     = {1'b0, ptr} * 16'h6D2B;
    reg  [7:0]  mem_q = 8'd0;

    always @(posedge clk) begin
        mem_q <= x[15:8] ^ x[7:0];
    end

    reg [2:0] state  = IDLE;
    reg [3:0] bitcnt = 4'd0;
    reg [1:0] wcnt   = 2'd0;
    reg [7:0] shift  = 8'd0, tx = 8'd0;
    reg       rw     = 1'b0, nack = 1'b0, sda_oe = 1'b0;

    assign sda_pin = sda_oe ? 1'b0 : 1'bz;

    always @(posedge clk) begin
        if (start) begin
            state  <= RXADDR;
            bitcnt <= 4'd0;
            sda_oe <= 1'b0;
        end else if (stop) begin
            state  <= IDLE;
            sda_oe <= 1'b0;
        end else case (state)
            RXADDR: begin
                if (scl_rise) begin
                    shift  <= {shift[6:0], sda_f};
                    bitcnt <= bitcnt + 4'd1;
                end
                if (scl_fall && bitcnt == 4'd8) begin
                    if (shift[7:1] == ADDR) begin
                        rw     <= shift[0];
                        wcnt   <= 2'd0;
                        sda_oe <= 1'b1;
                        state  <= ACK;
                    end else begin
                        state  <= IDLE;
                    end
                end
            end

            ACK: if (scl_fall) begin
                if (rw) begin
                    sda_oe <= ~mem_q[7];
                    tx     <= {mem_q[6:0], 1'b0};
                    ptr    <= ptr + 15'd1;
                    bitcnt <= 4'd1;
                    state  <= READ;
                end else begin
                    sda_oe <= 1'b0;
                    bitcnt <= 4'd0;
                    state  <= WRITE;
                end
            end

            WRITE: begin
                if (scl_rise) begin
                    shift  <= {shift[6:0], sda_f};
                    bitcnt <= bitcnt + 4'd1;
                end
                if (scl_fall && bitcnt == 4'd8) begin
                    if (wcnt == 2'd0)      ptr[14:8] <= shift[6:0];
                    else if (wcnt == 2'd1) ptr[7:0]  <= shift;
                    if (wcnt != 2'd3)      wcnt      <= wcnt + 2'd1;
                    sda_oe <= 1'b1;
                    state  <= ACK;
                end
            end

            READ: if (scl_fall) begin
                if (bitcnt == 4'd8) begin
                    sda_oe <= 1'b0;
                    state  <= MACK;
                end else begin
                    sda_oe <= ~tx[7];
                    tx     <= {tx[6:0], 1'b0};
                    bitcnt <= bitcnt + 4'd1;
                end
            end

            MACK: begin
                if (scl_rise) nack <= sda_f;
                if (scl_fall) begin
                    if (!nack) begin
                        sda_oe <= ~mem_q[7];
                        tx     <= {mem_q[6:0], 1'b0};
                        ptr    <= ptr + 15'd1;
                        bitcnt <= 4'd1;
                        state  <= READ;
                    end else begin
                        state  <= IDLE;
                    end
                end
            end

            default: sda_oe <= 1'b0;
        endcase
    end
endmodule
