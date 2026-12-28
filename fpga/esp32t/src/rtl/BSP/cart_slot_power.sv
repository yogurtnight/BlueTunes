// Cartridge slot power on newer boards (VERSION_DET strapped low).
//
// Newer Chromatic boards have a power switch and a level shifter for the
// cartridge slot, both controlled by the FPGA; without them the slot is dead
// (white screen, no cartridge found). Order and times as in ModRetro's FPGA
// code since 18.11: power, ~60 ms later the shifter, ~15 ms later the game.
// While the Chromatic is switched off (it may still run from USB) the slot's
// lines are low, so nothing leaks into the cartridge.
//
// Older boards have neither (VERSION_DET floats high): bus_on is always 1 and
// this module changes nothing there.
`default_nettype none

module cart_slot_power
#(
    parameter integer UP_BIT     = 20,   // 2^20 / 16.777 MHz = 62 ms
    parameter integer SETTLE_BIT = 18    // 2^18 / 16.777 MHz = 16 ms, also the power-down time
)
(
    input  wire clk,            // hClk
    input  wire reset_n,        // PLL lock
    input  wire switch_on,      // the Chromatic's power switch
    input  wire version_detect,
    output reg  legacy_board,   // latched at start-up
    output wire power_en,
    output wire shifter_en,
    output wire ready,          // the game may run
    output wire bus_on,         // the core (or maintenance) drives the slot
    output wire drive_low       // hold the slot's lines low
);
    localparam [1:0] OFF = 2'd0, UP = 2'd1, RUN = 2'd2, DOWN = 2'd3;

    (* ASYNC_REG = "TRUE" *) reg [1:0] switch_sync;
    (* ASYNC_REG = "TRUE" *) reg [1:0] version_sync;
    reg [2:0] version_valid;
    reg [1:0] state;
    reg [UP_BIT:0] timer;

    always @(posedge clk or negedge reset_n)
        if (!reset_n) begin
            switch_sync   <= 2'b00;
            version_sync  <= 2'b11;
            version_valid <= 3'b000;
            legacy_board  <= 1'b0;
            state         <= OFF;
            timer         <= 'd0;
        end else begin
            switch_sync  <= {switch_sync[0], switch_on};
            version_sync <= {version_sync[0], version_detect};
            version_valid <= {version_valid[1:0], 1'b1};
            if (!version_valid[2]) legacy_board <= version_sync[1];

            timer <= timer + 1'b1;
            case (state)
                OFF: begin
                    timer <= 'd0;
                    if (version_valid[2] && switch_sync[1]) state <= UP;
                end
                UP:
                    if (!switch_sync[1]) begin
                        state <= DOWN;
                        timer <= 'd0;
                    end else if (timer[UP_BIT] && timer[SETTLE_BIT]) state <= RUN;
                RUN: begin
                    timer <= 'd0;
                    if (!switch_sync[1]) state <= DOWN;
                end
                DOWN: if (timer[SETTLE_BIT]) state <= OFF;
            endcase
        end

    assign power_en   = state == UP || state == RUN;
    assign shifter_en = (state == UP && timer[UP_BIT]) || state == RUN;
    assign ready      = state == RUN;
    assign bus_on     = legacy_board || ready;
    assign drive_low  = version_valid[2] && !legacy_board && state == OFF;
endmodule

`default_nettype wire
