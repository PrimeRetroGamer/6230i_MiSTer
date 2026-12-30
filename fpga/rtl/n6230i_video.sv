// SPDX-License-Identifier: GPL-3.0-or-later
// The analog output, for a CRT TV: the phone's 208 x 208 screen from block RAM in the middle of a 15.6 kHz raster,
// 240 lines at 59.6 Hz (NTSC) or 288 at 50.1 Hz (PAL), a line for each of its rows. Across, a phone pixel lasts the
// whole number of ce_pix that comes closest to square. HDMI does not come from here (6230i.sv).
//
// The output changes only with ce_pix: the analog converter shows every clock.
module n6230i_video
(
	input             clk,                  // 50 MHz
	input             reset,

	input             pal,                  // taken over between two frames
	output            frame_start,          // the raster is past the picture

	input             wr_en,                // n6230i_ddr: four RGB565 pixels a beat, the first in the low bits
	input      [13:0] wr_addr,
	input      [63:0] wr_data,
	input             shown,

	output            ce_pix,
	output reg        hs,
	output reg        vs,
	output reg        hbl,
	output reg        vbl,
	output reg [23:0] rgb
);

localparam LCD = 208;
localparam H_ACTIVE = 1280, H_SYNC = 128, H_TOTAL = 1600;  // in ce_pix, every second clock
localparam V_FP = 4, V_SYNC = 3;

// the first line and column of the picture and the first line after it, by system
reg         pal1;
wire  [8:0] v_active = pal1 ? 9'd288 : 9'd240;
wire  [8:0] v_total  = pal1 ? 9'd312 : 9'd262;
wire [10:0] h_sync0  = pal1 ? 11'(H_ACTIVE + 48) : 11'(H_ACTIVE + 64);
wire  [2:0] width    = pal1 ? 3'd3 : 3'd4;                  // of a phone pixel, in ce_pix
wire [10:0] x0       = pal1 ? 11'((H_ACTIVE - 3 * LCD) / 2) : 11'((H_ACTIVE - 4 * LCD) / 2);
wire  [8:0] y0       = pal1 ? 9'((288 - LCD) / 2) : 9'((240 - LCD) / 2);
wire  [8:0] y1       = y0 + 9'(LCD);

reg div;
always @(posedge clk) div <= !reset && !div;
assign ce_pix = !div;

reg [10:0] hc;
reg  [8:0] vc;
always @(posedge clk) begin
	if (reset) begin
		hc   <= 11'd0;
		vc   <= 9'd0;
		pal1 <= pal;
	end else if (ce_pix) begin
		hc <= hc + 1'd1;
		if (hc == H_TOTAL - 1) begin
			hc <= 11'd0;
			vc <= vc + 1'd1;
			if (vc == v_total - 1'd1) begin
				vc   <= 9'd0;
				pal1 <= pal;
			end
		end
	end
end

// the phone's column and row at hc and vc
reg        in_x;
reg  [7:0] x;
reg  [2:0] sub;
wire       in_y = vc >= y0 && vc < y1;
wire [7:0] y    = 8'(vc - y0);
always @(posedge clk) begin
	if (reset)
		in_x <= 1'd0;
	else if (ce_pix) begin
		sub <= sub + 1'd1;
		if (sub == width - 1'd1) begin
			sub <= 3'd0;
			x   <= x + 1'd1;
			if (x == 8'(LCD - 1)) in_x <= 1'd0;
		end
		if (hc == x0 - 1'd1) begin
			sub  <= 3'd0;
			x    <= 8'd0;
			in_x <= 1'd1;
		end
	end
end

// the copy starts right below the picture and takes a fraction of a millisecond: the next picture's first line is at
// least 54 lines away (3.4 ms)
assign frame_start = ce_pix && hc == 11'd0 && vc == y1;

reg [63:0] ram [0:LCD * LCD / 4 - 1];
always @(posedge clk) if (wr_en) ram[wr_addr] <= wr_data;

// One stage to the next with ce_pix: the place, its word, the pixel. The word takes both clocks between two ce_pix.
wire [13:0] raddr = 14'(y) * 14'd52 + 14'(x[7:2]);
reg  [63:0] q;
always @(posedge clk) q <= ram[raddr];

reg         in1, hs1, vs1, hbl1, vbl1;
reg   [1:0] rsel;
reg  [63:0] q1;
wire [15:0] c = q1[16 * rsel +: 16];
always @(posedge clk) if (ce_pix) begin
	q1    <= q;
	rsel  <= x[1:0];
	in1   <= in_x && in_y;
	hbl1  <= hc >= H_ACTIVE;
	vbl1  <= vc >= v_active;
	hs1   <= hc >= h_sync0 && hc < h_sync0 + H_SYNC;
	vs1   <= vc >= v_active + V_FP && vc < v_active + V_FP + V_SYNC;

	hs    <= hs1;
	vs    <= vs1;
	hbl   <= hbl1;
	vbl   <= vbl1;
	rgb   <= in1 && shown ? {c[15:11], c[15:13], c[10:5], c[10:9], c[4:0], c[4:2]} : 24'd0;
end

endmodule
