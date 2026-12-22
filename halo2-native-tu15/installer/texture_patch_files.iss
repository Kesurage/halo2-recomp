{ Written by scripts/build_texture_pack.py; do not edit by hand. The files the texture update replaces
  or adds, with their new sizes; -1 for any other file. }
function TexturePatchFileBytes(Relative: String): Int64;
begin
  Result := -1;
  Relative := Lowercase(Relative);
  if Relative = 'color\weapons\82078e211fb24739_512x512_dxt1_plasma_rifle.dds' then Result := 22369796;
end;
