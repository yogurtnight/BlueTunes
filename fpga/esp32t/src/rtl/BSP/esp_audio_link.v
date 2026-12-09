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
// Music from the ESP32 is stepped up to the codec rate with linear
// interpolation (three steps per link frame). Game audio sent to the ESP32 is
// the average of three samples per link frame. Both divide by 3 with shifts
// and adds (x * 341 / 1024) instead of multipliers, to keep the design small.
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
    // Game audio to the ESP32: average of three samples, one per codec frame
    // period (taken at sub 0 of slots 0, 11 and 21, roughly 64 gClk apart).
    // ------------------------------------------------------------------
    wire take_game = (sub == 3'd0) && (slot == 5'd0 || slot == 5'd11 || slot == 5'd21);

    reg signed [17:0] acc_l, acc_r;     // sum of three 16-bit samples (|sum| <= 98304)
    reg        [31:0] tx_word;          // {left, right} sent during the next frame
    reg        [31:0] tx_sr;
    reg        [31:0] echo_word;        // last word received (test mode echo)

    // Divide by 3 without a multiplier: x * 341 / 1024 (= x / 3.0029), built
    // from four additions and rounded down. One unit per channel, shared:
    // at sub 0 of slot 0 it averages the game samples, at the other times
    // it gives a third of the music step (see the interpolation below).
    function signed [17:0] div3(input signed [17:0] x);
        reg signed [28:0] e, p;
        begin
            e = x;
            p = (e <<< 8) + (e <<< 6) + (e <<< 4) + (e <<< 2) + e + 29'sd512;
            div3 = p[27:10];
        end
    endfunction

    wire               avg_time = (sub == 3'd0) && (slot == 5'd0);
    wire signed [17:0] d_l, d_r;            // music step, from below
    wire signed [17:0] q_l = div3(avg_time ? acc_l : d_l);
    wire signed [17:0] q_r = div3(avg_time ? acc_r : d_r);

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            acc_l   <= 18'sd0;
            acc_r   <= 18'sd0;
            tx_word <= 32'd0;
        end else if (take_game) begin
            if (slot == 5'd0) begin
                // First sample of a new frame: close the previous sum.
                if (test && !enable)
                    tx_word <= {16'h8421, 16'h0F35};
                else if (test)
                    tx_word <= echo_word;
                else
                    tx_word <= {q_l[15:0], q_r[15:0]};
                acc_l   <= {{2{game_l[15]}}, game_l};
                acc_r   <= {{2{game_r[15]}}, game_r};
            end else begin
                acc_l   <= acc_l + {{2{game_l[15]}}, game_l};
                acc_r   <= acc_r + {{2{game_r[15]}}, game_r};
            end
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
    // Linear interpolation to the codec rate: three steps per frame, about
    // 64 gClk apart (end of slots 0, 10 and 21).
    // ------------------------------------------------------------------
    reg signed [15:0] base_l, base_r;       // previous sample
    wire signed [15:0] new_l = rx_word[31:16];
    wire signed [15:0] new_r = rx_word[15:0];

    wire step0 = slot_end && (slot == 5'd0);
    wire step1 = slot_end && (slot == 5'd10);
    wire step2 = slot_end && (slot == 5'd21);

    reg signed [15:0] cur_l, cur_r;         // sample being interpolated towards
    assign d_l = {{2{cur_l[15]}}, cur_l} - {{2{base_l[15]}}, base_l};
    assign d_r = {{2{cur_r[15]}}, cur_r} - {{2{base_r[15]}}, base_r};
    // base + third and base + 2 * third: the true results lie between base
    // and cur, so 16-bit wrap-around arithmetic gives them exactly.
    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            base_l  <= 16'sd0;  base_r  <= 16'sd0;
            cur_l   <= 16'sd0;  cur_r   <= 16'sd0;
            music_l <= 16'd0;   music_r <= 16'd0;
        end else if (!enable || test) begin
            base_l  <= 16'sd0;  base_r  <= 16'sd0;
            cur_l   <= 16'sd0;  cur_r   <= 16'sd0;
            music_l <= 16'd0;   music_r <= 16'd0;
        end else if (step0) begin
            // New sample arrived: interpolate from the last one towards it.
            base_l  <= cur_l;
            base_r  <= cur_r;
            cur_l   <= new_l;
            cur_r   <= new_r;
            music_l <= cur_l;
            music_r <= cur_r;
        end else if (step1) begin
            // base now holds the previous sample and cur the new one.
            music_l <= base_l + q_l[15:0];
            music_r <= base_r + q_r[15:0];
        end else if (step2) begin
            music_l <= base_l + {q_l[14:0], 1'b0};
            music_r <= base_r + {q_r[14:0], 1'b0};
        end
    end


endmodule
