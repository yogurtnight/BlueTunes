// webcam_mix.v
//
// Sound for the USB webcam: the game plus the music from the ESP32.
//
// The music arrives at 43690.67 samples/s and USB takes 44100/s. Taking the
// held samples directly would repeat one about 400 times a second, which
// sounds gritty, so the music glides from each sample to the next in 32 steps
// (one per bit slot of the audio link; esp_audio_link gives sub and slot).
//
// The ESP32 sends music 12 dB below full scale (for the codec's volume wheel,
// which the webcam doesn't have): it is raised by 6 dB here, and the sum is
// limited to 16 bits. With no music the game sound passes through unchanged.
//
// One adder of each kind does left, then right: the pairs a/b and d/e swap
// places at every step.

module webcam_mix (
    input  wire        clk,            // gClk, 8.388608 MHz
    input  wire        reset_n,
    input  wire [2:0]  sub,            // 0..5 within a bit slot
    input  wire [4:0]  slot,           // music_l/r change at the start of slot 1
    input  wire [15:0] game_l,
    input  wire [15:0] game_r,
    input  wire [15:0] music_l,
    input  wire [15:0] music_r,
    output reg  [15:0] out_l,
    output reg  [15:0] out_r
);
    reg [20:0] a, b;                   // music now, x32 (left, right)
    reg [16:0] d, e;                   // step per slot (left, right)

    wire        second = sub[0];       // right channel's turn
    wire [15:0] music  = second ? music_r : music_l;
    wire [15:0] game   = second ? game_r : game_l;

    wire [16:0] step = {music[15], music} - {a[20], a[20:5]};
    wire [20:0] next = a + {{4{d[16]}}, d};

    wire [18:0] sum  = {{3{game[15]}}, game} + {{2{a[20]}}, a[20:5], 1'b0};
    wire        over = (sum[18:15] != 4'b0000) && (sum[18:15] != 4'b1111);
    wire [15:0] mix  = over ? {sum[18], {15{~sum[18]}}} : sum[15:0];

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            a <= 21'd0;
            b <= 21'd0;
            d <= 17'd0;
            e <= 17'd0;
            out_l <= 16'd0;
            out_r <= 16'd0;
        end else begin
            // sub 0,1: new steps (once a frame); 2,3: glide; 4,5: mix
            a <= b;
            b <= (sub[2:1] == 2'd1) ? next : a;
            if (sub[2:1] == 2'd1 || (sub[2:1] == 2'd0 && slot == 5'd1)) begin
                d <= e;
                e <= (sub[2:1] == 2'd0) ? step : d;
            end
            if (sub == 3'd4) out_l <= mix;
            if (sub == 3'd5) out_r <= mix;
        end
    end
endmodule
