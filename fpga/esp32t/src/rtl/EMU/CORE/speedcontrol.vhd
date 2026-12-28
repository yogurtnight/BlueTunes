library IEEE;
use IEEE.std_logic_1164.all;
use IEEE.numeric_std.all;

entity speedcontrol is
   port
   (
      clk_sys     : in     std_logic;
      pause       : in     std_logic;
      speedup     : in     std_logic;
      cart_act    : in     std_logic;
      DMA_on      : in     std_logic;
      -- SD games: the next CPU tick needs a byte that has not arrived yet.
      hold        : in     std_logic := '0';
      hold_write  : in     std_logic := '0'; -- it is a write that has not landed yet
      hold_clear  : in     std_logic := '1';
      double_speed: in     std_logic := '0';
      ce          : out    std_logic := '0';
      ce_2x       : buffer std_logic := '0';
      refresh     : out    std_logic := '0';
      ff_on       : out    std_logic := '0'
   );
end entity;

architecture arch of speedcontrol is

   signal clkdiv           : unsigned(1 downto 0) := (others => '0'); 
                           
   signal cart_act_1       : std_logic := '0';
                           
   signal unpause_cnt      : integer range 0 to 15 := 0;    
   signal fastforward_cnt  : integer range 0 to 15 := 0;    
   
   signal refreshcnt       : integer range 0 to 127 := 0;
   signal sdram_busy       : integer range 0 to 1 := 0;
   
   type tstate is
   (
      NORMAL,
      PAUSED,
      FASTFORWARDSTART,
      FASTFORWARD,
      FASTFORWARDEND,
      RAMACCESS
   );
   signal state : tstate := NORMAL;

   -- Clocks the game is behind. Instead of letting the CPU alone wait for the
   -- memory, the whole core (CPU, video, sound, timers) stands still, so the
   -- game cannot tell. Afterwards ce comes every 3 clocks instead of 4 (every 2
   -- in double speed) until the time is made up. When it is a full 1023 clocks
   -- (61 us, about half a video line) behind, the core runs on and only the CPU waits, as before:
   -- the screen has 1.4 lines to spare, and a stuck memory cannot stop video.
   -- The last 15 are kept for late writes: they are done in a few clocks, but
   -- must be done before the next access starts, and that comes sooner now.
   signal owed        : unsigned(9 downto 0) := (others => '0');
   signal tick_due    : std_logic;
   signal hold_now    : std_logic;

begin

   tick_due <= '1' when clkdiv = "00" or (clkdiv = "10" and double_speed = '1') else '0';

   hold_now <= '1' when hold = '1' and tick_due = '1' and owed /= 1023 and
                        (hold_write = '1' or owed(9 downto 4) /= 63) else '0';

   process(clk_sys)
   begin
      if falling_edge(clk_sys) then
      
         ce          <= '0';
         ce_2x       <= '0';
         refresh     <= '0';
         
         cart_act_1  <= cart_act;
         
         if (refreshcnt > 0) then
            refreshcnt <= refreshcnt - 1;
         end if;

         case (state) is
         
            when NORMAL =>
               if (pause = '1' and clkdiv = "11" and cart_act = '0') then
                  state       <= PAUSED;
                  unpause_cnt <= 0;
               elsif (speedup = '1' and pause = '0' and DMA_on = '0' and clkdiv = "00") then
                  state           <= FASTFORWARDSTART;
                  fastforward_cnt <= 0;
               elsif (hold_now = '1') then
                  owed <= owed + 1;
               else
                  clkdiv <= clkdiv + 1;
                  if (tick_due = '1' and owed /= 0) then
                     clkdiv <= clkdiv + 2; -- leave out an idle clock
                     owed   <= owed - 1;
                  end if;
                  if (clkdiv = "00") then
                     ce <= '1';
                  end if;
                  if (clkdiv(0) = '0') then
                     ce_2x    <= '1';
                  end if;
               end if;
               
            when PAUSED =>
               if (unpause_cnt = 0) then
                  refresh <= '1';
               end if;
               
               if (pause = '0') then
                  if (unpause_cnt = 15) then
                     state <= NORMAL;
                  else
                     unpause_cnt <= unpause_cnt + 1;
                  end if;
               end if;
               
            when FASTFORWARDSTART =>
               if (fastforward_cnt = 15) then
                  state <= FASTFORWARD;
                  ff_on <= '1';
               else
                  fastforward_cnt <= fastforward_cnt + 1;
               end if;

            when FASTFORWARD =>
               if (pause = '1' or speedup = '0' or DMA_on = '1') then
                  state           <= FASTFORWARDEND;
                  fastforward_cnt <= 0;
                  if (clkdiv(0) = '1') then
                     clkdiv <= "10";
                  end if;
               elsif (cart_act = '1' and cart_act_1 = '0') then
                  state      <= RAMACCESS;
                  sdram_busy <= 1;
               elsif (cart_act = '0' and refreshcnt = 0) then
                  refreshcnt <= 127;
                  refresh    <= '1';
                  state      <= RAMACCESS;
                  sdram_busy <= 1;
               else
                  clkdiv(0) <= not clkdiv(0);
                  if (clkdiv(0) = '0') then
                     ce      <= '1';
                  end if;
                  ce_2x   <= '1';
               end if;
            
            when FASTFORWARDEND =>
               if (fastforward_cnt = 15) then
                  state <= NORMAL;
                  ff_on <= '0';
               else
                  fastforward_cnt <= fastforward_cnt + 1;
               end if;
               
            when RAMACCESS =>
               if (sdram_busy > 0) then
                  sdram_busy <= sdram_busy - 1;
               else
                  state <= FASTFORWARD;
               end if;
         
         end case;

         if (hold_clear = '1') then
            owed <= (others => '0');
         end if;
         
      end if;
   end process;
   
   

end architecture;
