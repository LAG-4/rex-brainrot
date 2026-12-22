-- rex-brainrot: gameplay and YouTube videos in panes beside your terminal.
-- See README.md for installation and options.

local M = {}

local here = debug.getinfo(1, "S").source:gsub("^@", ""):match("^(.*)/[^/]*$") or "."
local program = here .. "/../../brainrot"

local function run(ctx, args)
  if ctx.block_id == nil then error("Focus a terminal pane first.", 0) end
  local argv = { "python3", program }
  for _, arg in ipairs(args) do argv[#argv + 1] = arg end
  -- Don't wait for it to finish: the server holds the splits it asks for until
  -- this action returns. Wait just long enough to report a bad feed.
  local h, err = rex.exec.start(argv, { env = { REX_BLOCK = ctx.block_id }, detach = true })
  if h == nil then error(err, 0) end
  local r = h:wait(0.4)
  if r and not r.ok then
    local why = r.stderr:gsub("%s+$", "")
    error(why ~= "" and why or "brainrot failed", 0)
  end
end

-- opts: feeds (list), key (string), width (percent), fps, sound (boolean)
function M.setup(opts)
  opts = opts or {}
  local feeds = opts.feeds or { "subway" }

  local flags = {}
  if opts.width then flags[#flags + 1] = "--width=" .. opts.width end
  if opts.fps then flags[#flags + 1] = "--fps=" .. opts.fps end
  if opts.sound then flags[#flags + 1] = "--sound" end

  local function with_flags(first, rest)
    local args = { first }
    for _, value in ipairs(rest or {}) do args[#args + 1] = value end
    for _, flag in ipairs(flags) do args[#args + 1] = flag end
    return args
  end

  local function toggle(ctx) run(ctx, with_flags("toggle", feeds)) end

  rex.action{
    name = "brainrot_toggle",
    title = "Brainrot: Toggle",
    description = "Open gameplay videos beside this pane, or close them.",
    category = "Brainrot",
    keywords = "subway surfers minecraft parkour video adhd focus",
    run = toggle,
  }
  rex.action{
    name = "brainrot_play",
    title = "Brainrot: Play a YouTube Link…",
    description = "Stream a video in a pane beside this one.",
    category = "Brainrot",
    keywords = "youtube video url stream watch",
    args = { url = "string?" },
    run = function(ctx, args)
      local url = args and args.url
      if url == nil then
        local why
        url, why = rex.ui.input{ title = "YouTube link", placeholder = "https://youtu.be/…", confirm = "Play" }
        if url == nil then
          if why == "cancelled" or why == "timeout" then return end
          error("Can't ask for a link here. Pass url=…", 0)
        end
      end
      url = url:match("^%s*(.-)%s*$")
      if not url:match("^https?://") then error("That isn't a link.", 0) end
      run(ctx, with_flags(url))
    end,
  }
  rex.action{
    name = "brainrot_stop",
    title = "Brainrot: Stop",
    description = "Close every brainrot pane in this session.",
    category = "Brainrot",
    run = function(ctx) run(ctx, { "stop" }) end,
  }

  if opts.key then rex.bind(opts.key, "brainrot_toggle") end
end

return M
