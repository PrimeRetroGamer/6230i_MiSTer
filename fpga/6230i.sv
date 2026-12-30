// SPDX-License-Identifier: GPL-3.0-or-later
// Nokia 6230i on MiSTer: the core. The phone's ARM code runs on the HPS (core 1, under hps/mon); this core gives it
// MiSTer's gamepad, keyboard, screen and sound. The two sides meet only in DDR (rtl/n6230i_ddr.sv and n6230i_audio.sv),
// never on the HPS-to-FPGA bridge, so nothing here can stall an ARM core.

module emu
(
	`include "sys/emu_ports.vh"
);

///////// Ports this core does not use /////////
assign ADC_BUS  = 'Z;
assign USER_OUT = '1;
assign {UART_RTS, UART_TXD, UART_DTR} = 0;
assign {SD_SCK, SD_MOSI, SD_CS} = 'Z;
assign {SDRAM_DQ, SDRAM_A, SDRAM_BA, SDRAM_CLK, SDRAM_CKE, SDRAM_DQML, SDRAM_DQMH} = 'Z;
assign {SDRAM_nWE, SDRAM_nCAS, SDRAM_nRAS, SDRAM_nCS} = 'Z;

assign VGA_SL = 0;
assign VGA_F1 = 0;
assign VGA_SCALER  = 0;
assign VGA_DISABLE = 0;
assign HDMI_FREEZE = 0;
assign HDMI_BLACKOUT = 0;
assign HDMI_BOB_DEINT = 0;

assign AUDIO_S   = 1;                       // signed, from the player below
assign AUDIO_MIX = 0;

assign LED_DISK  = 0;
assign LED_POWER = 0;
assign LED_USER  = 0;
assign BUTTONS   = 0;

`include "build_id.v"
// status bits: the same option has the same bits in every phone core, and 0 is the default, the first choice
localparam CONF_STR = {
	"6230i;;",
	"-;",
	"F1,JARJAD,Install Java app;",          // hps/main: the path goes to n6230ictl, not the file to the core
	"-;",
	"O[2:1],Aspect ratio,Original,Full screen,[ARC1],[ARC2];",
	"O[3],Scale,Normal,Integer;",
	"-;",
	"O[5],TV system,NTSC,PAL;",
	"-;",
	"O[10:8],CPU speed,Limited,+50%,+100%,+200%,Unlimited;",
	"R[0],Restart phone;",
	"R[14],Shutdown and exit;",
	"-;",
	"J1,Select,Left soft,Right soft,Call,End,*,#,1,2,3,4,5,6,7,8,9,0,Volume up,Volume down;",
	"jn,A,X,B,L,R,Select,Start;",
	"jp,A,X,B,L,R,Select,Start;",
	"V,v",`BUILD_DATE
};

wire [127:0] status;
wire  [31:0] joystick_0;
wire  [10:0] ps2_key;
wire   [7:0] vibra;
wire  [21:0] gamma_bus;

hps_io #(.CONF_STR(CONF_STR)) hps_io
(
	.clk_sys(clk_sys),
	.HPS_BUS(HPS_BUS),
	.EXT_BUS(),
	.gamma_bus(gamma_bus),
	.forced_scandoubler(),
	.status(status),
	.joystick_0(joystick_0),
	.joystick_0_rumble({2{vibra}}),         // the phone has one motor, a gamepad two
	.ps2_key(ps2_key)
);

///////////////////////   CLOCK AND RESET   //////////////////////

wire clk_sys, pll_locked;                   // 50 MHz for everything
pll pll
(
	.refclk(CLK_50M),
	.rst(0),
	.outclk_0(clk_sys),
	.locked(pll_locked)
);

// both sources come from other clocks: brought into this one before use
reg [2:0] rst_s = 3'b111;
always @(posedge clk_sys) rst_s <= {rst_s[1:0], RESET | ~pll_locked};
wire reset = rst_s[2];

///////////////////////   INPUT AND OSD   ////////////////////////

// while the OSD is open Main sends no key's release
reg [1:0] osd_s;
always @(posedge clk_sys) osd_s <= {osd_s[0], OSD_STATUS};

wire [23:0] keys;
n6230i_input input_map
(
	.clk(clk_sys),
	.reset(reset),
	.release_kb(osd_s[1]),
	.joy(joystick_0),
	.ps2_key(ps2_key),
	.keys(keys)
);

// "Restart phone" and "Shutdown and exit" as counts, so the controller cannot miss one
reg [3:0] restarts, shutdowns;
reg [1:0] item_d;
always @(posedge clk_sys) begin
	item_d <= {status[14], status[0]};
	if (reset) begin
		restarts  <= 4'd0;
		shutdowns <= 4'd0;
	end else begin
		if (status[0] && !item_d[0])
			restarts <= restarts + 1'd1;
		if (status[14] && !item_d[1])
			shutdowns <= shutdowns + 1'd1;
	end
end

///////////////////////   SCREEN   ///////////////////////////////

wire        frame_start, wr_en, shown;
wire  [1:0] slot;
wire [13:0] wr_addr;
wire [63:0] wr_data;

wire        s_busy, s_ready, s_rd, s_we;    // the screen's side of the DDR port
wire  [7:0] s_burstcnt;
wire [28:0] s_addr;
wire [63:0] s_din;
n6230i_ddr ddr
(
	.clk(clk_sys),
	.reset(reset),
	.frame_start(frame_start),
	.keys({5'd0, status[10:8], keys}),       // PL_CORE_KEYS
	.requests({shutdowns, restarts}),
	.wr_en(wr_en),
	.wr_addr(wr_addr),
	.wr_data(wr_data),
	.shown(shown),
	.slot(slot),
	.vibra(vibra),
	.DDRAM_BUSY(s_busy),
	.DDRAM_BURSTCNT(s_burstcnt),
	.DDRAM_ADDR(s_addr),
	.DDRAM_DOUT(DDRAM_DOUT),
	.DDRAM_DOUT_READY(s_ready),
	.DDRAM_RD(s_rd),
	.DDRAM_DIN(s_din),
	.DDRAM_WE(s_we)
);

wire        ce_pix, hs, vs, hbl, vbl;
wire [23:0] rgb;
n6230i_video video
(
	.clk(clk_sys),
	.reset(reset),
	.pal(status[5]),
	.frame_start(frame_start),
	.wr_en(wr_en),
	.wr_addr(wr_addr),
	.wr_data(wr_data),
	.shown(shown),
	.ce_pix(ce_pix),
	.hs(hs),
	.vs(vs),
	.hbl(hbl),
	.vbl(vbl),
	.rgb(rgb)
);

///////////////////////   SOUND AND THE DDR PORT   ///////////////

wire        p_busy, p_ready, p_rd;    // the player's side
wire  [7:0] p_burstcnt;
wire [28:0] p_addr;
n6230i_audio audio
(
	.clk(clk_sys),
	.reset(reset),
	.ddr_busy(p_busy),
	.ddr_burstcnt(p_burstcnt),
	.ddr_addr(p_addr),
	.ddr_dout(DDRAM_DOUT),
	.ddr_dout_ready(p_ready),
	.ddr_rd(p_rd),
	.audio_l(AUDIO_L),
	.audio_r(AUDIO_R)
);

assign DDRAM_CLK = clk_sys;
assign DDRAM_BE  = 8'hFF;
n6230i_arb arb
(
	.clk(clk_sys),
	.reset(reset),
	.a_busy(s_busy),
	.a_burstcnt(s_burstcnt),
	.a_addr(s_addr),
	.a_dout_ready(s_ready),
	.a_rd(s_rd),
	.a_din(s_din),
	.a_we(s_we),
	.b_busy(p_busy),
	.b_burstcnt(p_burstcnt),
	.b_addr(p_addr),
	.b_dout_ready(p_ready),
	.b_rd(p_rd),
	.DDRAM_BUSY(DDRAM_BUSY),
	.DDRAM_BURSTCNT(DDRAM_BURSTCNT),
	.DDRAM_ADDR(DDRAM_ADDR),
	.DDRAM_DOUT_READY(DDRAM_DOUT_READY),
	.DDRAM_RD(DDRAM_RD),
	.DDRAM_DIN(DDRAM_DIN),
	.DDRAM_WE(DDRAM_WE)
);

///////////////////////   VIDEO OUT   ////////////////////////////

assign CLK_VIDEO = clk_sys;
assign CE_PIXEL  = ce_pix;
gamma_fast gamma
(
	.clk_vid(CLK_VIDEO),
	.ce_pix(ce_pix),
	.gamma_bus(gamma_bus),
	.HSync(hs),
	.VSync(vs),
	.HBlank(hbl),
	.VBlank(vbl),
	.DE(!hbl && !vbl),
	.RGB_in(rgb),
	.HSync_out(VGA_HS),
	.VSync_out(VGA_VS),
	.HBlank_out(),
	.VBlank_out(),
	.DE_out(VGA_DE),
	.RGB_out({VGA_R, VGA_G, VGA_B})
);

// HDMI: MiSTer's scaler reads the published picture itself, so the analog settings do not touch it. It gets another one
// only in its vertical blank. The monitor writes a slot again only when it is off the screen (hps/mon/present.c).
reg [2:0] fb_vbl;
reg [1:0] fb_slot;
reg       fb_shown;
always @(posedge clk_sys) begin
	fb_vbl <= {fb_vbl[1:0], FB_VBL};
	if (fb_vbl[1] && !fb_vbl[2]) begin
		fb_slot  <= slot;
		fb_shown <= shown;
	end
end
assign FB_EN          = 1'b1;
assign FB_FORMAT      = 5'b10100;           // RGB565, blue in the low bits
assign FB_WIDTH       = 12'd208;
assign FB_HEIGHT      = 12'd208;
assign FB_BASE        = 32'h33300000 + {13'd0, fb_slot, 17'd0};     // PL_PRESENT_BASE, PL_PRESENT_STRIDE
assign FB_STRIDE      = 14'd416;
assign FB_FORCE_BLANK = !fb_shown;

// the shape: square, a whole multiple of 208 lines if so chosen, or one of the OSD's
wire  [1:0] ar   = status[2:1];
reg  [11:0] side;
always @(posedge clk_sys)
	side <=
		HDMI_HEIGHT >= 12'd1456 ? 12'd1456 :
		HDMI_HEIGHT >= 12'd1248 ? 12'd1248 :
		HDMI_HEIGHT >= 12'd1040 ? 12'd1040 :
		HDMI_HEIGHT >= 12'd832 ? 12'd832 :
		HDMI_HEIGHT >= 12'd624 ? 12'd624 :
		HDMI_HEIGHT >= 12'd416 ? 12'd416 :
		12'd208;
// bit 12: a size, not a ratio
assign VIDEO_ARX = ar ? {11'd0, ar - 1'd1} : status[3] ? {1'b1, side} : 13'd1;
assign VIDEO_ARY = ar ? 13'd0              : status[3] ? {1'b1, side} : 13'd1;

endmodule
