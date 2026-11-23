module pin_test #(
    parameter CLK_HZ = 50_000_000   // adjust after measuring
)(
    input  wire clk,    // P128 (i_xtal)
    output wire p1,     // P1
    output wire p2,     // P2
    output wire cal     // P94: copy of p1, easy to probe
);
    localparam TICKS = 2 * CLK_HZ;

    reg [31:0] cnt   = 0;
    reg [1:0]  state = 0;

    always @(posedge clk) begin
        if (cnt == TICKS - 1) begin
            cnt   <= 0;
            state <= state + 1'b1;
        end else
            cnt <= cnt + 1'b1;
    end

    assign p1  = state[0];
    assign p2  = state[1];
    assign cal = state[0];
endmodule
