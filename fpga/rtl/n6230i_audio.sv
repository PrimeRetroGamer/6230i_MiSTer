// SPDX-License-Identifier: GPL-3.0-or-later
// The phone's sound from the audio ring in DDR (the monitor makes it in hps/mon/snd.c and queues it in present.c).
//
// The ring (hps/common/n6230i_platform.h PL_AUD_*): 16384 frames of 16-bit little-endian stereo at 48 kHz, two frames
// per 64-bit beat, left in the low half. WR (written by the monitor) counts frames written since the phone started;
// its low 14 bits are the ring position.
//
// WR is read once a millisecond. Playing starts from the first value after reset, so older ring contents are
// skipped. It starts once PRIME frames (25 ms) are queued, or when nothing has been added for IDLE ms (a key click
// is 5 ms with nothing after it), and stops when the ring is empty. A WR more than a ring ahead, or behind (the
// phone restarted), moves the player to WR.
//
// The phone's clock (the monitor's) and ours are different crystals, so the play rate follows the queue: 0.1 %
// faster above HIGH frames, 0.1 % slower below LOW.
module n6230i_audio #(parameter integer CLK_HZ = 50000000)
(
	input             clk,              // also DDRAM_CLK
	input             reset,

	// a client of rtl/n6230i_arb.sv: one beat a transfer
	input             ddr_busy,
	output      [7:0] ddr_burstcnt,
	output reg [28:0] ddr_addr,
	input      [63:0] ddr_dout,
	input             ddr_dout_ready,
	output reg        ddr_rd,

	output reg [15:0] audio_l,          // signed
	output reg [15:0] audio_r
);

localparam [31:0] WR_PA   = 32'h33380000;       // PL_AUD_WR
localparam [31:0] RING_PA = 32'h33381000;       // PL_AUD_RING
localparam [31:0] FRAMES  = 32'd16384;          // PL_AUD_FRAMES
localparam [31:0] PRIME   = 32'd1200;
localparam [31:0] LOW     = 32'd600;
localparam [31:0] HIGH    = 32'd1800;
localparam  [7:0] IDLE    = 8'd20;
localparam [31:0] RATE    = 32'd48000;
localparam [31:0] TRIM    = 32'd48;

assign ddr_burstcnt = 8'd1;

// the 48 kHz tick, and the millisecond
reg [31:0] rate, tacc;
reg        tick;
reg  [5:0] ms_n;
wire [31:0] tacc_n = tacc + rate;
always @(posedge clk) begin
	tick <= 1'b0;
	if (reset) begin
		tacc <= 32'd0;
	end else if (tacc_n >= CLK_HZ) begin
		tacc <= tacc_n - CLK_HZ;
		tick <= 1'b1;
	end else
		tacc <= tacc_n;
end

localparam S_FREE = 2'd0, S_WR = 2'd1, S_BEAT = 2'd2;
reg  [1:0] st;
reg        synced, playing;
reg        want_wr;
reg [31:0] wr, rd;
reg  [7:0] idle;
reg        have;                    // beat holds the two frames at have_at
reg        drop;                    // the beat on its way was asked before the player moved
reg [30:0] have_at, ask_at;
reg [63:0] beat;

wire [31:0] avail   = wr - rd;
wire        far     = avail > FRAMES - 32'd480;
wire        have_ok = have && have_at == rd[31:1];
wire [31:0] frame   = rd[0] ? beat[63:32] : beat[31:0];
wire [31:0] wr_new  = ddr_dout[31:0];
wire [31:0] fill    = wr_new - rd;

always @(posedge clk) begin
	if (!ddr_busy)
		ddr_rd <= 1'b0;
	if (reset) begin
		st       <= S_FREE;
		ddr_rd   <= 1'b0;
		synced   <= 1'b0;
		playing  <= 1'b0;
		want_wr  <= 1'b0;
		have     <= 1'b0;
		drop     <= 1'b0;
		wr       <= 32'd0;
		rd       <= 32'd0;
		idle     <= 8'd0;
		ms_n     <= 6'd0;
		rate     <= RATE;
		audio_l  <= 16'd0;
		audio_r  <= 16'd0;
	end else begin
		case (st)
		S_FREE:                 // nothing in flight: next beat to play first, then WR
			if (!ddr_rd) begin
				if (playing && !have_ok && avail != 32'd0) begin
					ddr_rd   <= 1'b1;
					ddr_addr <= RING_PA[31:3] + {16'd0, rd[13:1]};
					ask_at   <= rd[31:1];
					st       <= S_BEAT;
				end else if (want_wr) begin
					ddr_rd   <= 1'b1;
					ddr_addr <= WR_PA[31:3];
					want_wr  <= 1'b0;
					st       <= S_WR;
				end
			end
		S_WR:
			if (ddr_dout_ready) begin
				wr <= wr_new;
				if (!synced) begin
					rd     <= wr_new;
					synced <= 1'b1;
				end else begin
					idle <= wr_new != wr ? 8'd0 : idle != 8'hFF ? idle + 8'd1 : idle;
					if (playing)
						rate <= fill > HIGH ? RATE + TRIM : fill < LOW ? RATE - TRIM : RATE;
				end
				st <= S_FREE;
			end
		S_BEAT:
			if (ddr_dout_ready) begin
				beat    <= ddr_dout;
				have    <= ~drop;
				have_at <= ask_at;
				drop    <= 1'b0;
				st      <= S_FREE;
			end
		default:
			st <= S_FREE;
		endcase

		if (synced && far) begin
			rd      <= wr;
			playing <= 1'b0;
			have    <= 1'b0;
			if (st == S_BEAT && !ddr_dout_ready)
				drop <= 1'b1;
		end else if (!playing) begin
			rate <= RATE;
			if (synced && avail != 32'd0 && (avail >= PRIME || idle >= IDLE))
				playing <= 1'b1;
		end

		if (tick) begin
			ms_n <= ms_n == 6'd47 ? 6'd0 : ms_n + 6'd1;
			if (ms_n == 6'd47)
				want_wr <= 1'b1;
			if (!playing || far) begin
				audio_l <= 16'd0;
				audio_r <= 16'd0;
			end else if (avail == 32'd0) begin
				audio_l <= 16'd0;
				audio_r <= 16'd0;
				playing <= 1'b0;
			end else if (have_ok) begin
				audio_l <= frame[15:0];
				audio_r <= frame[31:16];
				rd      <= rd + 32'd1;
			end
			// beat not here yet (behind a long screen burst): hold the last frame for this tick
		end
	end
end

endmodule
