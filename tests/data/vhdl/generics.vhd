-- A top entity to set generics of: width has no default.
entity generics is
  generic (width : positive; inverted : boolean := false; title : string := "none");
  port (a : in bit_vector(width - 1 downto 0); y : out bit_vector(width - 1 downto 0));
end entity;

architecture rtl of generics is
begin
  g : if inverted generate
    y <= not a;
  else generate
    y <= a;
  end generate;
end architecture;
