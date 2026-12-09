`timescale 1ns/1ps
`default_nettype none

// Testbench for esp_audio_link.v. The "ESP32" here is a plain I2S (Philips)
// slave written only from the protocol rules: WS low = left; a WS change seen
// at a BCLK rising edge means the next bit slot is that channel's MSB; data
// is sampled on rising edges and driven (20 ns late) after falling edges.
//
// Run with Icarus Verilog:
//   iverilog -g2012 -o tb sim/esp_audio_link_tb.sv src/rtl/BSP/esp_audio_link.v
//   vvp tb
// Prints PASS or FAIL lines and a final summary.

module esp_audio_link_tb;
    reg clk = 1'b0;
    reg reset_n = 1'b0;
    reg enable = 1'b0;
    reg test = 1'b0;
    reg [15:0] game_l = 16'd0, game_r = 16'd0;
    wire [15:0] music_l, music_r;
    wire bclk, ws, sd_to_esp;
    reg sd_from_esp = 1'b0;

    always #59.6 clk = ~clk;    // gClk, 8.389 MHz

    esp_audio_link dut (
        .clk(clk), .reset_n(reset_n), .enable(enable), .test(test),
        .game_l(game_l), .game_r(game_r),
        .music_l(music_l), .music_r(music_r),
        .bclk(bclk), .ws(ws), .sd_to_esp(sd_to_esp), .sd_from_esp(sd_from_esp)
    );

    // ---------------- I2S slave model ("ESP32") ----------------
    reg        ws_seen = 1'b0, ws_seen_valid = 1'b0;
    reg        rx_arm = 1'b0, rx_ch = 1'b0;
    integer    rx_bits = 0;
    reg [15:0] rx_val = 16'd0, rx_left = 16'd0;
    reg        rx_have_left = 1'b0;
    reg [15:0] got_l = 16'd0, got_r = 16'd0;
    integer    frames_rx = 0;

    reg        tx_arm_next = 1'b0, tx_next_ch = 1'b0;
    integer    tx_bits = 0;
    reg [15:0] tx_val = 16'd0, tx_pending_r = 16'd0;
    reg [15:0] send_l = 16'd0, send_r = 16'd0;   // what the "ESP32" sends
    integer    frames_tx = 0;

    // history of sent / received words, for the echo test
    reg [31:0] sent_hist [0:1023];
    reg [31:0] recv_hist [0:1023];

    always @(posedge bclk) begin
        if (rx_arm) begin
            rx_val = {rx_val[14:0], sd_to_esp};
            rx_bits = rx_bits + 1;
            if (rx_bits == 16) begin
                rx_arm = 1'b0;
                if (rx_ch == 1'b0) begin
                    rx_left = rx_val; rx_have_left = 1'b1;
                end else if (rx_have_left) begin
                    got_l = rx_left; got_r = rx_val;
                    recv_hist[frames_rx % 1024] = {rx_left, rx_val};
                    frames_rx = frames_rx + 1;
                end
            end
        end
        if (ws_seen_valid && ws != ws_seen) begin
            rx_arm = 1'b1; rx_ch = ws; rx_bits = 0; rx_val = 16'd0;
            tx_arm_next = 1'b1; tx_next_ch = ws;
        end
        ws_seen = ws; ws_seen_valid = 1'b1;
    end

    always @(negedge bclk) begin
        if (tx_arm_next) begin
            tx_arm_next = 1'b0;
            if (tx_next_ch == 1'b0) begin
                tx_val = send_l; tx_pending_r = send_r;
                sent_hist[frames_tx % 1024] = {send_l, send_r};
                frames_tx = frames_tx + 1;
            end else begin
                tx_val = tx_pending_r;
            end
            tx_bits = 16;
        end
        if (tx_bits > 0) begin
            sd_from_esp <= #20 tx_val[tx_bits - 1];
            tx_bits = tx_bits - 1;
        end else begin
            sd_from_esp <= #20 1'b0;
        end
    end

    // ---------------- checks ----------------
    integer failures = 0;
    task check(input bit cond, input [8*64-1:0] what);
        begin
            if (cond) $display("PASS  %0s", what);
            else begin $display("FAIL  %0s", what); failures = failures + 1; end
        end
    endtask

    task wait_frames(input integer n);
        integer target;
        begin
            target = frames_rx + n;
            while (frames_rx < target) @(posedge clk);
        end
    endtask

    integer i, d, match_delay;
    reg ok;

    initial begin
        repeat (10) @(posedge clk);
        reset_n = 1'b1;

        // 1) Normal mode: game audio goes out, music comes in.
        game_l = 16'd1234; game_r = -16'sd4321;
        send_l = 16'h1357; send_r = -16'sd9000;
        enable = 1'b1; test = 1'b0;
        wait_frames(20);
        check(got_l == 16'd1234 && got_r == -16'sd4321, "game audio reaches the ESP32 (left/right in order)");
        check(music_l == 16'h1357 && music_r == -16'sd9000, "music from the ESP32 settles at the sent value");

        // full-scale extremes both ways
        game_l = 16'h8000; game_r = 16'h7FFF;
        send_l = 16'h8000; send_r = 16'h7FFF;
        wait_frames(20);
        check(got_l == 16'h8000 && got_r == 16'h7FFF, "full-scale game samples pass unchanged");
        check(music_l == 16'h8000 && music_r == 16'h7FFF, "full-scale music samples pass unchanged");

        // 2) Music disabled: nothing is mixed in.
        enable = 1'b0;
        wait_frames(5);
        check(music_l == 16'd0 && music_r == 16'd0, "music is zero while the link is disabled");

        // 3) Test pattern (test, not enabled).
        test = 1'b1; enable = 1'b0;
        wait_frames(10);
        check(got_l == 16'h8421 && got_r == 16'h0F35, "test pattern 8421/0F35 received");

        // 4) Echo (test and enabled): a changing sequence comes back intact.
        enable = 1'b1;
        for (i = 0; i < 40; i = i + 1) begin
            send_l = 16'h1000 + i * 16'h0101;
            send_r = 16'hF000 - i * 16'h0203;
            wait_frames(1);
        end
        wait_frames(5);
        match_delay = -1;
        for (d = 0; d < 6 && match_delay < 0; d = d + 1) begin
            ok = 1'b1;
            for (i = 10; i < 30; i = i + 1)
                if (recv_hist[(frames_rx - 1 - i) % 1024] != sent_hist[(frames_tx - 1 - i - d) % 1024]) ok = 1'b0;
            if (ok) match_delay = d;
        end
        check(match_delay >= 0, "echo test returns the ESP32's own words");
        check(music_l == 16'd0 && music_r == 16'd0, "no music reaches the codec during tests");

        $display("%0s: %0d failure(s)", failures ? "FAILED" : "ALL PASSED", failures);
        $finish;
    end

    initial begin
        #200_000_000;
        $display("FAIL  timeout");
        $finish;
    end
endmodule

`default_nettype wire
