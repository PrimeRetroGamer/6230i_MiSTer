// SPDX-License-Identifier: GPL-3.0-or-later
// MiSTer's gamepad and keyboard -> the 6230i's keys, one bit a key (N6230IK_* in hps/common/n6230i_platform.h).
//
// Gamepad: joystick_0 bits 0-3 are right, left, down, up, then the buttons in the order of 6230i.sv's J1 line, which
// has 0 behind 9.
// Keyboard: arrows, Enter = Select, F1 / F2 = soft keys, F5 = Call, Esc = End, Backspace = right soft key (Clear is
// there on the 6230i), digits, '-' or keypad * for *, '=' or keypad / for #, Page Up / Down = volume.
// No power key: the OSD's "Shutdown and exit" and "Restart phone" switch the phone off and on.
module n6230i_input
(
	input             clk,
	input             reset,
	input             release_kb,           // lets go of every keyboard key
	input      [31:0] joy,
	input      [10:0] ps2_key,
	output     [23:0] keys
);

localparam [4:0] UP = 0, DOWN = 1, LEFT = 2, RIGHT = 3, SELECT = 4, LSOFT = 5, RSOFT = 6, CALL = 7, KEND = 8,
           STAR = 9, HASH = 10, D0 = 11, VOLUP = 21, VOLDOWN = 22;

wire [23:0] pad = {1'b0, joy[22:21], joy[19:11], joy[20], joy[10:4], joy[0], joy[1], joy[2], joy[3]};

// Two places a phone key: a second keyboard key for the same phone key has its own bit, so letting go of one of them
// does not release the other.
reg [23:0] kb0, kb1;
reg        tog;
reg  [4:0] k;
reg        known, second;
always @(*) begin
	known  = 1'b1;
	second = 1'b0;
	k      = 5'd0;
	case (ps2_key[8:0])
		9'h175: k = UP;
		9'h172: k = DOWN;
		9'h16B: k = LEFT;
		9'h174: k = RIGHT;
		9'h05A: k = SELECT;
		9'h15A: begin k = SELECT; second = 1'b1; end
		9'h005: k = LSOFT;
		9'h006: k = RSOFT;
		9'h066: begin k = RSOFT; second = 1'b1; end
		9'h003: k = CALL;
		9'h076: k = KEND;
		9'h04E: k = STAR;
		9'h07C: begin k = STAR; second = 1'b1; end
		9'h055: k = HASH;
		9'h14A: begin k = HASH; second = 1'b1; end
		9'h045: k = D0;
		9'h016: k = D0 + 5'd1;
		9'h01E: k = D0 + 5'd2;
		9'h026: k = D0 + 5'd3;
		9'h025: k = D0 + 5'd4;
		9'h02E: k = D0 + 5'd5;
		9'h036: k = D0 + 5'd6;
		9'h03D: k = D0 + 5'd7;
		9'h03E: k = D0 + 5'd8;
		9'h046: k = D0 + 5'd9;
		9'h070: begin k = D0;        second = 1'b1; end
		9'h069: begin k = D0 + 5'd1; second = 1'b1; end
		9'h072: begin k = D0 + 5'd2; second = 1'b1; end
		9'h07A: begin k = D0 + 5'd3; second = 1'b1; end
		9'h06B: begin k = D0 + 5'd4; second = 1'b1; end
		9'h073: begin k = D0 + 5'd5; second = 1'b1; end
		9'h074: begin k = D0 + 5'd6; second = 1'b1; end
		9'h06C: begin k = D0 + 5'd7; second = 1'b1; end
		9'h075: begin k = D0 + 5'd8; second = 1'b1; end
		9'h07D: begin k = D0 + 5'd9; second = 1'b1; end
		9'h17D: k = VOLUP;
		9'h17A: k = VOLDOWN;
		default: known = 1'b0;
	endcase
end

always @(posedge clk) begin
	tog <= ps2_key[10];
	if (reset | release_kb) begin
		kb0 <= 24'd0;
		kb1 <= 24'd0;
	end else if (tog != ps2_key[10] && known) begin
		if (second)
			kb1[k] <= ps2_key[9];
		else
			kb0[k] <= ps2_key[9];
	end
end

assign keys = pad | kb0 | kb1;

endmodule
