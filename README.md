# rex-brainrot

Subway Surfers and Minecraft parkour in panes beside your
[Rex](https://www.superlogical.com/rex) terminal, for when one stream of
information isn't enough. Plays any YouTube link or video file too.

![Rex with Subway Surfers and Minecraft parkour playing beside a terminal](docs/demo.webp)

It draws real video with the Kitty graphics protocol, so it works on Rex 1.0
without custom blocks.

## Requirements

- Rex 1.0 or later on macOS. Linux should work but is untested.
- Python 3.9 or later (`python3`)
- [ffmpeg](https://ffmpeg.org)
- [yt-dlp](https://github.com/yt-dlp/yt-dlp) or [uv](https://docs.astral.sh/uv/) for YouTube, including the built-in feeds

```sh
brew install ffmpeg yt-dlp
```

## Install

With [Amber](https://github.com/rawnly/amber), add this to your plugins and run
`amber install`:

```lua
{ "LAG-4/rex-brainrot", opts = { key = "cmd+shift+b" } },
```

Or clone it:

```sh
git clone https://github.com/LAG-4/rex-brainrot ~/.config/rex/plugins/rex-brainrot
```

then add this to `~/.config/rex/init.lua` and run `rex config reload`:

```lua
require("plugins.rex-brainrot").setup({ key = "cmd+shift+b" })
```

## Use

Press your key, or open the command palette and search for "brainrot":

- **Brainrot: Toggle** opens your feeds beside the focused pane, or closes them.
- **Brainrot: Play a YouTube Link…** asks for a link and streams it.
- **Brainrot: Stop** closes every brainrot pane in the session.

Click a video pane, then `space` pauses, `m` toggles sound and `q` quits.

## Options

All are optional.

```lua
setup({
  key = "cmd+shift+b",               -- no key by default
  feeds = { "subway", "minecraft" }, -- stacked top to bottom; default { "subway" }
  width = 32,                        -- percent of the window
  fps = 30,
  sound = false,                     -- play the first feed's audio
})
```

A feed is `subway`, `minecraft`, a video link, the path of a video file, or
`surf`, a small original endless runner you can actually play (arrows and
space). `surf` needs a C compiler, and plays itself until you press a key.

If Rex shows the panes at an even width, turn off Autobalance splits in its
settings. If the video looks dim, raise Inactive Pane Content Opacity.

## Command line

The plugin is a thin layer over one script, which also works on its own:

```sh
./brainrot subway minecraft
./brainrot "https://youtu.be/..."
./brainrot get      # save the built-in clips, so they play offline
./brainrot stop
```

## Credits

No gameplay footage is bundled apart from the demo above. The built-in feeds
stream "no copyright" gameplay from OrbitalNCG on YouTube:
[subway](https://www.youtube.com/watch?v=Hy3p8Tg8bBo) and
[minecraft](https://www.youtube.com/watch?v=7yl7Wc1dtWc). This project isn't
affiliated with Superlogical, SYBO or Mojang.

MIT licensed.
