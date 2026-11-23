module i2c_test (
    input  wire clk,      // P128, 50 MHz
    input  wire scl_pin,  // P1
    inout  wire sda_pin   // P2
);
    localparam [6:0] ADDR = 7'h42;
    localparam IDLE=0, RXADDR=1, ACK=2, WRITE=3, READ=4, MACK=5;

    reg [2:0] scl_s = 3'b111, sda_s = 3'b111;
    always @(posedge clk) begin
        scl_s <= {scl_s[1:0], scl_pin};
        sda_s <= {sda_s[1:0], sda_pin};
    end
    wire scl = scl_s[1], sda = sda_s[1];
    wire scl_rise = ~scl_s[2] &  scl_s[1];
    wire scl_fall =  scl_s[2] & ~scl_s[1];
    wire start = scl &  sda_s[2] & ~sda_s[1];
    wire stop  = scl & ~sda_s[2] &  sda_s[1];

    reg [2:0] state = IDLE;
    reg [3:0] bitcnt;
    reg [7:0] shift, tx, data = 8'hA5;
    reg rw, nack, sda_oe = 0;

    assign sda_pin = sda_oe ? 1'b0 : 1'bz;   // open-drain

    always @(posedge clk) begin
        if (start) begin
            state <= RXADDR; bitcnt <= 0; sda_oe <= 0;
        end else if (stop) begin
            state <= IDLE; sda_oe <= 0;
        end else case (state)
            RXADDR: begin
                if (scl_rise) begin shift <= {shift[6:0], sda}; bitcnt <= bitcnt + 1; end
                if (scl_fall && bitcnt == 8) begin
                    if (shift[7:1] == ADDR) begin
                        rw <= shift[0]; sda_oe <= 1; state <= ACK;
                    end else state <= IDLE;
                end
            end
            ACK: if (scl_fall) begin
                if (rw) begin
                    sda_oe <= ~data[7]; tx <= {data[6:0],1'b0};
                    bitcnt <= 1; state <= READ;
                end else begin
                    sda_oe <= 0; bitcnt <= 0; state <= WRITE;
                end
            end
            WRITE: begin
                if (scl_rise) begin shift <= {shift[6:0], sda}; bitcnt <= bitcnt + 1; end
                if (scl_fall && bitcnt == 8) begin
                    data <= shift; sda_oe <= 1; state <= ACK;
                end
            end
            READ: if (scl_fall) begin
                if (bitcnt == 8) begin sda_oe <= 0; state <= MACK; end
                else begin
                    sda_oe <= ~tx[7]; tx <= {tx[6:0],1'b0}; bitcnt <= bitcnt + 1;
                end
            end
            MACK: begin
                if (scl_rise) nack <= sda;
                if (scl_fall) begin
                    if (!nack) begin
                        sda_oe <= ~data[7]; tx <= {data[6:0],1'b0};
                        bitcnt <= 1; state <= READ;
                    end else state <= IDLE;
                end
            end
            default: sda_oe <= 0;
        endcase
    end
endmodule
