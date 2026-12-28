-- An instance of a component nothing defines: only loaded, as an unknown
-- cell with the pins the component declares, when unknown designs are allowed.
library ieee;
use ieee.std_logic_1164.all;

entity unknown_top is
  port (a : in std_logic; y : out std_logic_vector(1 downto 0));
end entity;

architecture rtl of unknown_top is
  component mystery port (i : in std_logic; o : out std_logic_vector(1 downto 0)); end component;
begin
  u : mystery port map (i => a, o => y);
end architecture;
