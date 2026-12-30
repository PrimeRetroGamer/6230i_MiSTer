// SPDX-License-Identifier: GPL-3.0-or-later
// The screen and the mailbox. Everything between the core and the ARM side goes through DDR (n6230i_platform.h); the
// sound is n6230i_audio.sv's:
//  - once a frame, on frame_start, it reads the monitor's PUB word and, if it names a picture, copies that slot
//    (208 x 208 RGB565, 10816 beats of four pixels) into the screen's block RAM through wr_*;
//  - every millisecond it writes the mailbox: magic and keys, then a running count and the OSD's word.
// One request is out at a time, and a mailbox write goes in between two bursts of a picture.
//
// reset must include the framework's RESET: that ends a DDR read in flight without its data, and a reader left waiting
// for it would wait for ever.
module n6230i_ddr
#(
	parameter [31:0] CORE_BASE    = 32'h33201000,   // PL_CORE_BASE
	parameter [31:0] PRESENT_BASE = 32'h33300000,   // PL_PRESENT_BASE, slots of 0x20000 bytes
	parameter        MS_CLOCKS    = 50000
)
(
	input             clk,
	input             reset,

	input             frame_start,          // one clock, at the start of the vertical blank
	input      [31:0] keys,
	input       [7:0] requests,             // what was chosen in the OSD (PL_CORE_OSD)

	output reg        wr_en,
	output reg [13:0] wr_addr,              // in beats
	output reg [63:0] wr_data,
	output reg        shown,                // the block RAM holds a whole picture that is to be seen
	output reg  [1:0] slot,                 // the picture last published
	output reg  [7:0] vibra,                // how strongly the phone vibrates

	input             DDRAM_BUSY,
	output reg  [7:0] DDRAM_BURSTCNT,
	output reg [28:0] DDRAM_ADDR,
	input      [63:0] DDRAM_DOUT,
	input             DDRAM_DOUT_READY,
	output reg        DDRAM_RD,
	output reg [63:0] DDRAM_DIN,
	output reg        DDRAM_WE
);

localparam [31:0] MAGIC = 32'h69303332;     // N6230I_CORE_MAGIC
localparam        BURST = 64;
localparam        BEATS = 208 * 208 / 4;     // whole bursts

localparam [2:0] IDLE = 0, PUB = 1, PIC = 2, MBOX0 = 3, MBOX1 = 4;
reg  [2:0] state;
reg [15:0] ms;
reg        ms_due, frame_due, copying;
reg [31:0] beat;                            // the mailbox's running count
reg [23:0] pictures;
reg [13:0] got;                             // beats of the picture received
reg  [6:0] left;                            // beats of this burst still to come

always @(posedge clk) begin
	wr_en <= 1'b0;
	if (reset) begin
		state     <= IDLE;
		ms        <= 16'd0;
		ms_due    <= 1'b0;
		frame_due <= 1'b0;
		copying   <= 1'b0;
		beat      <= 32'd0;
		pictures  <= 24'd0;
		shown     <= 1'b0;
		vibra     <= 8'd0;
		DDRAM_RD  <= 1'b0;
		DDRAM_WE  <= 1'b0;
	end else begin
		if (ms == 16'(MS_CLOCKS - 1)) begin
			ms     <= 16'd0;
			ms_due <= 1'b1;
		end else
			ms <= ms + 1'd1;
		if (frame_start)
			frame_due <= 1'b1;

		// a request is taken on a clock with BUSY low
		if (!DDRAM_BUSY) begin
			DDRAM_RD <= 1'b0;
			DDRAM_WE <= 1'b0;
		end

		case (state)
			IDLE:
				if (ms_due) begin
					ms_due         <= 1'b0;
					beat           <= beat + 1'd1;
					DDRAM_ADDR     <= CORE_BASE[31:3] + 29'd8;
					DDRAM_DIN      <= {keys, MAGIC};
					DDRAM_BURSTCNT <= 8'd1;
					DDRAM_WE       <= 1'b1;
					state          <= MBOX0;
				end else if (copying) begin
					DDRAM_ADDR     <= PRESENT_BASE[31:3] + {13'd0, slot, got};
					DDRAM_BURSTCNT <= 8'(BURST);
					DDRAM_RD       <= 1'b1;
					left           <= 7'(BURST);
					state          <= PIC;
				end else if (frame_due) begin
					frame_due      <= 1'b0;
					DDRAM_ADDR     <= CORE_BASE[31:3];
					DDRAM_BURSTCNT <= 8'd1;
					DDRAM_RD       <= 1'b1;
					state          <= PUB;
				end

			PUB:
				if (DDRAM_DOUT_READY) begin
					state <= IDLE;
					vibra <= DDRAM_DOUT[15:8];
					if (DDRAM_DOUT[31]) begin
						slot    <= DDRAM_DOUT[1:0];
						got     <= 14'd0;
						copying <= 1'b1;
					end else
						shown <= 1'b0;
				end

			PIC:
				if (DDRAM_DOUT_READY) begin
					wr_en   <= 1'b1;
					wr_addr <= got;
					wr_data <= DDRAM_DOUT;
					got     <= got + 1'd1;
					left    <= left - 1'd1;
					if (left == 7'd1) begin
						state <= IDLE;
						if (got == 14'(BEATS - 1)) begin
							copying  <= 1'b0;
							shown    <= 1'b1;
							pictures <= pictures + 1'd1;
						end
					end
				end

			MBOX0:
				if (!DDRAM_BUSY) begin
					DDRAM_ADDR <= CORE_BASE[31:3] + 29'd9;
					DDRAM_DIN  <= {pictures, requests, beat};
					DDRAM_WE   <= 1'b1;
					state      <= MBOX1;
				end

			MBOX1:
				if (!DDRAM_BUSY)
					state <= IDLE;

			default:
				state <= IDLE;
		endcase
	end
end

endmodule
