-- Entry point for a plain clone in ~/.config/rex/plugins/rex-brainrot.
local here = debug.getinfo(1, "S").source:gsub("^@", ""):match("^(.*)/[^/]*$") or "."
return dofile(here .. "/lua/rex-brainrot/init.lua")
