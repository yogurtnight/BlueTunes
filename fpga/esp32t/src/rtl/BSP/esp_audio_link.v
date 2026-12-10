// esp_audio_link.v
//
// Audio link between the FPGA and the ESP32 on the four "I2S" pins that the
// board already routes between them (ESP32 IO33/IO25/IO26/IO27).
//
//   FPGA -> ESP32 : bit clock (BCLK), word select (WS), game audio (sd_to_esp)
//   ESP32 -> FPGA : music (sd_from_esp)
//
// The FPGA is the clock master so the ESP32 runs exactly in step with the
// codec: one link frame lasts 192 gClk cycles = three codec frames, i.e.
// 8.388608 MHz / 192 = 43690.67 frames/s (the codec runs at 131072/s).
//
// Format: standard ("Philips") I2S, 16-bit stereo in 16-bit slots, so 32 bit
// slots per frame of 6 gClk each (BCLK = 1.398 MHz). WS low = left channel.
// WS changes one bit slot before the MSB of each channel. Data changes on the
// falling edge of BCLK and is sampled on the rising edge.
//
// Music from the ESP32 is held for three codec frames per sample; game audio
// to the ESP32 is one sample per link frame. Both are as small as possible:
// the FPGA is nearly full.
//
// All samples are signed 16-bit.
//
// Test mode (for the ESP32's "audio linktest" console command, so its side can
// be checked and adjusted without rebuilding the FPGA):
//   test & !enable : the ESP32 receives a fixed pattern, left 16'h8421 and
//                    right 16'h0F35, instead of game audio (checks its input).
//   test &  enable : the ESP32 receives back exactly the words it sent
//                    (checks its output). Music is not mixed in during tests.

module esp_audio_link (
    input  wire        clk,            // gClk, 8.388608 MHz
    input  wire        reset_n,
    input  wire        enable,         // use music from the ESP32 (else output 0)
    input  wire        test,           // link test mode (see above)

    input  wire [15:0] game_l,
    input  wire [15:0] game_r,

    output reg  [15:0] music_l,
    output reg  [15:0] music_r,

    output reg         bclk,
    output reg         ws,
    output wire        sd_to_esp,
    input  wire        sd_from_esp
);

    // ------------------------------------------------------------------
    // Timing: sub = gClk cycle within a bit slot (0..5), slot = 0..31.
    // BCLK is low for sub 0..2 and high for sub 3..5.
    // ------------------------------------------------------------------
    reg [2:0] sub;
    reg [4:0] slot;
    wire      slot_end   = (sub == 3'd5);
    wire [4:0] next_slot = slot + 5'd1;

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            sub  <= 3'd0;
            slot <= 5'd0;
            bclk <= 1'b0;
            ws   <= 1'b0;
        end else begin
            if (slot_end) begin
                sub  <= 3'd0;
                slot <= next_slot;
                ws   <= next_slot[4];           // slots 16..31: right channel
            end else begin
                sub <= sub + 3'd1;
            end
            if (sub == 3'd2) bclk <= 1'b1;      // rising edge at start of sub 3
            if (slot_end)    bclk <= 1'b0;      // falling edge at start of sub 0
        end
    end

    // ------------------------------------------------------------------
    // Game audio to the ESP32: one sample per link frame, taken at the
    // start of the frame. The core's own audio filter (a low-pass at the
    // codec rate) already removes what could fold back, so no averaging.
    // ------------------------------------------------------------------
    reg        [31:0] tx_word;          // {left, right} sent during the next frame
    reg        [31:0] tx_sr;
    reg        [31:0] echo_word;        // last word received (test mode echo)

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n)
            tx_word <= 32'd0;
        else if (sub == 3'd0 && slot == 5'd0) begin
            if (test && !enable)
                tx_word <= {16'h8421, 16'h0F35};
            else if (test)
                tx_word <= echo_word;
            else
                tx_word <= {game_l, game_r};
        end
    end

    // Shift out MSB first. Load when entering slot 1 (one slot after WS
    // falls), shift at every other slot boundary. The right channel's LSB
    // therefore goes out in slot 0 of the next frame, as I2S requires.
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n)
            tx_sr <= 32'd0;
        else if (slot_end) begin
            if (slot == 5'd0) tx_sr <= tx_word;
            else              tx_sr <= {tx_sr[30:0], 1'b0};
        end
    end
    assign sd_to_esp = tx_sr[31];

    // ------------------------------------------------------------------
    // Music from the ESP32. The pin is synchronized (two flops); the value
    // used at the end of sub 5 was on the pin at the end of sub 3, i.e. one
    // gClk after the BCLK rising edge, well inside the bit.
    // ------------------------------------------------------------------
    reg rx_s1, rx_s2;
    reg [30:0] rx_sr;
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            rx_s1 <= 1'b0;
            rx_s2 <= 1'b0;
            rx_sr <= 31'd0;
        end else begin
            rx_s1 <= sd_from_esp;
            rx_s2 <= rx_s1;
            if (slot_end) rx_sr <= {rx_sr[29:0], rx_s2};
        end
    end
    // Complete word at the end of slot 0: bits from slots 1..31 of the
    // previous frame plus this frame's slot 0 (right channel LSB).
    wire [31:0] rx_word = {rx_sr, rx_s2};

    // Last complete word from the ESP32, for the echo test.
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n)
            echo_word <= 32'd0;
        else if (slot_end && slot == 5'd0)
            echo_word <= rx_word;
    end

    // ------------------------------------------------------------------
    // Music to the codec: each sample is held for its three codec frames,
    // and frames the ESP32 dropped (all zeros) are skipped.
    // (The repeats sit above 23 kHz, where nothing hears them; interpolating
    // would cost logic this nearly full FPGA doesn't have.)
    // ------------------------------------------------------------------
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            music_l <= 16'd0;
            music_r <= 16'd0;
        end else if (!enable || test) begin
            music_l <= 16'd0;
            music_r <= 16'd0;
        end else if (slot_end && slot == 5'd0 && rx_word[31:16] != 16'd0) begin
            // A first sample of exactly 0 means the ESP32's I2S slipped and
            // sent an empty frame (its music never contains a 0): keep
            // playing the previous sample instead of a dropout.
            music_l <= rx_word[31:16];
            music_r <= rx_word[15:0];
        end
    end

endmodule
