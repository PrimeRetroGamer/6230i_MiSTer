// SPDX-License-Identifier: GPL-3.0-or-later
// Two clients on MiSTer's DDRAM port: A the screen and mailbox (n6230i_ddr.sv), B the sound (n6230i_audio.sv), which
// only reads. Each sees an ordinary DDRAM port (it holds RD or WE until BUSY is low), has at most one transaction in
// flight, and writes single beats. A client owns the port until its last read beat returns or its write is accepted;
// the sound goes first, as its reads are one beat and cannot wait long. The busy signals are combinational from the
// owner, as the port's own BUSY is to its user.
module n6230i_arb
(
	input             clk,
	input             reset,

	output            a_busy,
	input       [7:0] a_burstcnt,
	input      [28:0] a_addr,
	output            a_dout_ready,
	input             a_rd,
	input      [63:0] a_din,
	input             a_we,

	output            b_busy,
	input       [7:0] b_burstcnt,
	input      [28:0] b_addr,
	output            b_dout_ready,
	input             b_rd,

	input             DDRAM_BUSY,
	output      [7:0] DDRAM_BURSTCNT,
	output     [28:0] DDRAM_ADDR,
	input             DDRAM_DOUT_READY,
	output            DDRAM_RD,
	output     [63:0] DDRAM_DIN,
	output            DDRAM_WE
);

localparam [1:0] NONE = 0, A = 1, B = 2;
reg [1:0] own;
reg [7:0] left;                             // read beats still to come

wire sa = own == A, sb = own == B;
wire waiting = left != 8'd0;                // the request is taken: the client must not see its next one accepted

assign DDRAM_BURSTCNT = sb ? b_burstcnt : a_burstcnt;
assign DDRAM_ADDR     = sb ? b_addr : a_addr;
assign DDRAM_DIN      = a_din;
assign DDRAM_RD       = ~waiting & (sa & a_rd | sb & b_rd);
assign DDRAM_WE       = ~waiting & sa & a_we;
assign a_busy         = ~sa | waiting | DDRAM_BUSY;
assign b_busy         = ~sb | waiting | DDRAM_BUSY;
assign a_dout_ready   = sa & DDRAM_DOUT_READY;
assign b_dout_ready   = sb & DDRAM_DOUT_READY;

always @(posedge clk) begin
	if (reset) begin
		own  <= NONE;
		left <= 8'd0;
	end else if (own == NONE) begin
		if (b_rd)
			own <= B;
		else if (a_rd | a_we)
			own <= A;
	end else if (waiting) begin
		if (DDRAM_DOUT_READY) begin
			left <= left - 8'd1;
			if (left == 8'd1)
				own <= NONE;
		end
	end else if (!DDRAM_BUSY) begin
		if (DDRAM_RD)
			left <= DDRAM_BURSTCNT;
		else
			own <= NONE;                    // a write is done once it is taken
	end
end

endmodule
