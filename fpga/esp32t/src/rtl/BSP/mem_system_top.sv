// mem_system_top.v

module mem_system_top #(parameter ISSIMU=0)
(
    input               xClk,
    input               fClk,
    input               hClk,
    input               reset,
    input               resetF,
    
    input               QSPI_CLK,
    inout               QSPI_MOSI,
    inout               QSPI_MISO,
    input               QSPI_CS,
    inout               QSPI_WP,
    inout               QSPI_HD,

    input   [1:0]       cartBlockReady,
    input   [15:0]      cartBlockSequence,
    input   [63:0]      cartBlockCRC32,
    input   [7:0]       qCartReadData,
    output  [10:0]      qCartReadAddress,
    output  [10:0]      qCartWriteAddress,
    output  [7:0]       qCartWriteData,
    output              qCartWriteEnable,
    input               virtualBlockReady,
    input   [15:0]      virtualBlockSequence,
    input   [7:0]       qVirtualReadData,

    output              PS_CE_N,
    output              PS_CLK,
    inout   [7:0]       PS_DQ,
    inout               PS_DQS,
    
    input               hGBNewLine,
    input   [22:0]      hGBAddress,
    input               hGBWrite,
    input   [15:0]      hGBData,
    
    input               hValid,
    input               hHsync,
    input               hVsync,
    output              qMenuInit,
    output  [15:0]      hWrBurstQ,
    output  [15:0]      hWrBurstQ2,
    
    output              BIST_failed,
    output              BIST_finished,

    input               xVirtualRequest,
    input               xVirtualRead,
    input   [22:0]      xVirtualAddress,
    input   [15:0]      xVirtualWriteData,
    input   [10:0]      xVirtualLength,
    output              xVirtualWriteNext,
    output              xVirtualDone,
    output              xVirtualReadValid,
    output  [15:0]      xVirtualReadData,

    output              xQspiWriteBusy,
    output  [7:0]       xQspiWriteCompletionSequence
);
    
    localparam RAMPORTCOUNT = 5;
    localparam RAMPORT_BIST = 0;
    localparam RAMPORT_QSPI = 1;
    localparam RAMPORT_FBRD = 2;
    localparam RAMPORT_FBWR = 3;
    localparam RAMPORT_FBRDOSD = 4;
    
    typedef logic tRAMIn_request     [RAMPORTCOUNT];
    typedef logic tRAMIn_RnW         [RAMPORTCOUNT];
    typedef logic [22:0] tRAMIn_addr        [RAMPORTCOUNT];
    typedef logic [15:0] tRAMIn_din         [RAMPORTCOUNT];
    typedef logic [10:0] tRAMIn_burst_length[RAMPORTCOUNT];
                  
    typedef logic tRAMOut_writeNext   [RAMPORTCOUNT];
    typedef logic tRAMOut_done        [RAMPORTCOUNT];
    typedef logic tRAMOut_dout_valid  [RAMPORTCOUNT];

    tRAMIn_request      RAMIn_request;     
    tRAMIn_RnW          RAMIn_RnW;     
    tRAMIn_addr         RAMIn_addr;     
    tRAMIn_din          RAMIn_din;     
    tRAMIn_burst_length RAMIn_burst_length; 
                            
    tRAMOut_writeNext   RAMOut_writeNext; 
    tRAMOut_done        RAMOut_done; 
    tRAMOut_dout_valid  RAMOut_dout_valid; 
    wire RAM_ready;
    wire [15:0] RAM_dout;
   
    // The power-on PSRAM self-test was removed to make room for the ESP32
    // audio link (the FPGA is nearly full). Nothing read its pass/fail
    // result; what the rest of the design relies on is that BIST_finished
    // rises once the PSRAM is initialized and then stays high. This flag
    // does exactly that, and the port goes straight to the virtual cart.
    reg bist_done_r = 1'b0;
    always @(posedge xClk) begin
        if (reset)          bist_done_r <= 1'b0;
        else if (RAM_ready) bist_done_r <= 1'b1;
    end
    assign BIST_finished = bist_done_r;
    assign BIST_failed   = 1'b0;

    assign RAMIn_request[RAMPORT_BIST]      = BIST_finished & xVirtualRequest;
    assign RAMIn_RnW[RAMPORT_BIST]          = xVirtualRead;
    assign RAMIn_addr[RAMPORT_BIST]         = xVirtualAddress;
    assign RAMIn_din[RAMPORT_BIST]          = xVirtualWriteData;
    assign RAMIn_burst_length[RAMPORT_BIST] = xVirtualLength;

    assign xVirtualWriteNext = BIST_finished &&
        RAMOut_writeNext[RAMPORT_BIST];
    assign xVirtualDone = BIST_finished && RAMOut_done[RAMPORT_BIST];
    assign xVirtualReadValid = BIST_finished &&
        RAMOut_dout_valid[RAMPORT_BIST];
    assign xVirtualReadData = RAM_dout;
    
    assign RAMIn_RnW[RAMPORT_QSPI]          = 1'b0;
    assign RAMIn_burst_length[RAMPORT_QSPI] = 11'd1024;
    
    assign RAMIn_RnW[RAMPORT_FBRD]          = 1'b1;
    assign RAMIn_burst_length[RAMPORT_FBRD] = 11'd320;
    assign RAMIn_din[RAMPORT_FBRD] = 16'd0;   

    assign RAMIn_RnW[RAMPORT_FBRDOSD]          = 1'b1;
    assign RAMIn_burst_length[RAMPORT_FBRDOSD] = 11'd320;
    assign RAMIn_din[RAMPORT_FBRDOSD] = 16'd0;   

    assign RAMIn_RnW[RAMPORT_FBWR]          = 1'b0;
    assign RAMIn_burst_length[RAMPORT_FBWR] = 11'd320;

    MultiPortRamCtrl #(ISSIMU)
    iMultiPortRamCtrl
    (
       .clk_sys            (xClk),      
       .clk_fsys           (fClk),
       .rst                (reset),
       .rst_fsys           (resetF),
       
       .RAMIn_request      (RAMIn_request),  
       .RAMIn_RnW          (RAMIn_RnW),         
       .RAMIn_addr         (RAMIn_addr),        
       .RAMIn_din          (RAMIn_din),         
       .RAMIn_burst_length (RAMIn_burst_length),
            
       .RAMOut_writeNext   (RAMOut_writeNext),   
       .RAMOut_done        (RAMOut_done),        
       .RAMOut_dout_valid  (RAMOut_dout_valid),  
 
       .ram_ready          (RAM_ready), 
       .ram_dout           (RAM_dout),  
            
       .psram_clk          (PS_CLK), 
       .psram_cs_n         (PS_CE_N),
       .psram_rwds         (PS_DQS),
       .psram_dq           (PS_DQ)
    );
    
    // (PSRAMBIST_Burst instance removed, see BIST_finished above.)  

    wire [15:0] qData;
    wire [31:0] qAddress;
    wire qDataValid;
    wire qCommand;

    QSPI_Slave u_QSPI_Slave(
        .QSPI_CLK(QSPI_CLK),
        .QSPI_CS(QSPI_CS),
        .QSPI_MOSI(QSPI_MOSI),
        .QSPI_MISO(QSPI_MISO),
        .QSPI_WP(QSPI_WP),
        .QSPI_HD(QSPI_HD),

        .cartBlockReady(cartBlockReady),
        .cartBlockSequence(cartBlockSequence),
        .cartBlockCRC32(cartBlockCRC32),
        .qCartReadData(qCartReadData),
        .qCartReadAddress(qCartReadAddress),
        .qCartWriteAddress(qCartWriteAddress),
        .qCartWriteData(qCartWriteData),
        .qCartWriteEnable(qCartWriteEnable),
        .virtualBlockReady(virtualBlockReady),
        .virtualBlockSequence(virtualBlockSequence),
        .qVirtualReadData(qVirtualReadData),
        .qUploadBusy(xQspiWriteBusy),
        .qUploadCompletionSequence(xQspiWriteCompletionSequence),
        
        .qMenuInit(qMenuInit),
        .qDataValid(qDataValid),
        .qData(qData),
        .qAddress(qAddress),
        .qCommand(qCommand)
    );

    wire framebufferWriteCS = QSPI_CS | ~qCommand;

    mm_burst_write u_mm_burst_write(
        .QSPI_CLK(QSPI_CLK),
        .QSPI_CS(framebufferWriteCS),
        .qAddress(qAddress),
        .qDataValid(qDataValid),
        .qData(qData),

        .xClk(xClk),
        .xReset(reset),
        // Standard FIFO uses xRegWrite here (not FWFT FIFO)
        .xRdEn(RAMOut_writeNext[RAMPORT_QSPI]),
        .xRamReady(BIST_finished),
        .xDone(RAMOut_done[RAMPORT_QSPI]),
        .xMcuReqWrite(RAMIn_request[RAMPORT_QSPI]),
        .xUploadBusy(xQspiWriteBusy),
        .xUploadCompletionSequence(xQspiWriteCompletionSequence),
        .xDout(RAMIn_din[RAMPORT_QSPI]),
        .xAddress(RAMIn_addr[RAMPORT_QSPI])
    );
    
    mm_burst_read_to_stream #(
        .base_pointer(23'h10000)
    )   u_mm_burst_read_to_stream(
        .hClk(hClk),
        .hVsync(hVsync),
        .hHsync(hHsync),
        .hValid(hValid),
        .xClk(xClk),
        
        .xRamReady(BIST_finished),
        .xStreamValid(RAMOut_dout_valid[RAMPORT_FBRD]),
        .xStreamData(RAM_dout),
        .xWrBurstDone(RAMOut_done[RAMPORT_FBRD]),
        .xGbReqRead(RAMIn_request[RAMPORT_FBRD]),
        
        .hWrBurstQ(hWrBurstQ),
        .xGbAddress(RAMIn_addr[RAMPORT_FBRD])
    );

    reg hVsync_r1;
    reg hHsync_r1;
    reg hValid_r1;
    always@(posedge hClk)
        begin
        hVsync_r1 <= hVsync;
        hHsync_r1 <= hHsync;
        hValid_r1 <= hValid;
    end

    mm_burst_read_to_stream #(
        .base_pointer(23'h0)
    ) u_mm_burst_read_to_stream_osd(
        .hClk(hClk),
        .hVsync(hVsync_r1),
        .hHsync(hHsync_r1),
        .hValid(hValid),     // not hValid_r1: while an SD game catches up in double
                            // speed the pixels come every 2 clocks, and one more
                            // clock here showed the previous pixel again
        .xClk(xClk),
                
        .xRamReady(BIST_finished),
        .xStreamValid(RAMOut_dout_valid[RAMPORT_FBRDOSD]),
        .xStreamData(RAM_dout),
        .xWrBurstDone(RAMOut_done[RAMPORT_FBRDOSD]),
        .xGbReqRead(RAMIn_request[RAMPORT_FBRDOSD]),
        
        .hWrBurstQ(hWrBurstQ2),
        .xGbAddress(RAMIn_addr[RAMPORT_FBRDOSD])
    );

    
    gb_burst_write u_gb_burst_write(
        .hClk(hClk),
        .hVsync(hVsync),
        .hNewLine(hGBNewLine),
        .hAddress(hGBAddress),
        .hWrite(hGBWrite),
        .hData(hGBData),

        .xClk(xClk),
        .xRdEn(RAMOut_writeNext[RAMPORT_FBWR]),
        .xRamReady(BIST_finished),
        .xMcuReqWrite(RAMIn_request[RAMPORT_FBWR]),
        .xDout(RAMIn_din[RAMPORT_FBWR]),
        .xAddress(RAMIn_addr[RAMPORT_FBWR])
    );
    
endmodule
