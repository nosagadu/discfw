import re

import pytest

from harness.ui import PAUSE, PLAY

pytestmark = pytest.mark.ui


DAWN = "Alpha Band/First Light/01 Dawn.flac"
LONG = "Long/Long Song.flac"
MENU = [
    "Play order",
    "Queue",
    "Add to playlist…",
    "Go to folder",
    "Lyrics",
    "Song info",
    "Cover style",
    "Sleep timer",
]
ORDERS = {
    "Sequential": ("1", "0", "0"),
    "Shuffle": ("1", "1", "0"),
    "Sequential, no loop": ("0", "0", "0"),
    "Repeat one": ("1", "0", "1"),
    "Single track": ("0", "0", "1"),
}


def now_playing(ui, mpd, *uris, play=True):
    for u in uris:
        mpd.cmd(f'add "{u}"')
    if play:
        mpd.cmd("play 0")
    ui.goto("nowplaying")
    if play:
        title = mpd.current()["Title"]
        return ui.wait(
            lambda s: s["title"] == title and s["state"] == PLAY, what="song in UI"
        )
    return ui.state()


def buttons(ui):
    return sorted(
        (t for t in ui.targets() if t.kind == "button"), key=lambda t: (t.y > 250, t.x)
    )


def transport(ui):
    return [b for b in buttons(ui) if b.y > 250]


def tap(ui, t):
    ui.tap(t.x, t.y)


def cover(ui):
    return next(
        t for t in ui.targets() if t.kind == "obj" and abs(t.x - 180) < 10 and t.w > 80
    )


def open_menu(ui):
    tap(ui, buttons(ui)[1])
    st = ui.state()
    assert (st["modalk"], st["modalt"]) == ("menu", "Now playing")
    return ui.rows().texts()


def menu(ui, item):
    open_menu(ui)
    ui.tap_row(item)
    return ui.state()


def flags(st):
    return st["repeat"], st["random"], st["single"]


def active(ui):
    return [r.text for r in ui.rows().items if r.active]


def lyric_line(ui, text):
    for line in ui.dump("top"):
        m = re.search(r"label (-?\d+),(-?\d+) (\d+)x(\d+).* text=(.*)$", line)
        if m and m.group(5) == text:
            x, y, w, h = map(int, m.groups()[:4])
            return x + w // 2, y + h // 2
    raise AssertionError(f"no lyric line {text!r}")


def test_buttons_layout(ui, mpd):
    now_playing(ui, mpd, LONG)
    queue, menu_btn = buttons(ui)[:2]
    assert queue.x < 100 < 260 < menu_btn.x
    prev, play, nxt = transport(ui)
    assert prev.x < play.x < nxt.x
    assert play.w > prev.w == nxt.w
    # Arc layout: prev/next sit higher, play is the lowest button.
    assert prev.y == nxt.y < play.y
    assert 240 < prev.y < 280 < play.y < 340


def test_transport_buttons_drive_mpd(ui, mpd):
    now_playing(ui, mpd, LONG, LONG, LONG, play=False)
    prev, play, nxt = transport(ui)
    tap(ui, play)
    mpd.wait(lambda s: s["state"] == "play" and s["song"] == "0", what="playing song 0")
    tap(ui, nxt)
    mpd.wait(lambda s: s["song"] == "1", what="next song")
    tap(ui, nxt)
    mpd.wait(lambda s: s["song"] == "2", what="next song")
    tap(ui, prev)
    mpd.wait(lambda s: s["song"] == "1", what="previous song")
    tap(ui, play)
    mpd.wait(lambda s: s["state"] == "pause", what="paused")
    assert ui.wait(lambda s: s["state"] == PAUSE)["pos"] == 1
    tap(ui, play)
    mpd.wait(lambda s: s["state"] == "play" and s["song"] == "1", what="resumed")


def test_queue_button_opens_queue(ui, mpd):
    now_playing(ui, mpd, LONG)
    tap(ui, buttons(ui)[0])
    assert ui.state()["nav"] == "home>nowplaying>queue"
    assert [r.text for r in ui.rows().items if not r.header] == ["Long Song"]


def test_menu_items(ui, mpd):
    now_playing(ui, mpd, LONG)
    assert open_menu(ui) == MENU
    ui.back()
    assert ui.state()["modal"] == 0


def test_play_order_pick_sets_mpd_flags(ui, mpd):
    now_playing(ui, mpd, LONG)
    current = "Sequential, no loop"
    assert flags(mpd.status()) == ORDERS[current]
    for label in [
        "Shuffle",
        "Repeat one",
        "Single track",
        "Sequential",
        "Sequential, no loop",
    ]:
        st = menu(ui, "Play order")
        assert (st["modalk"], st["modalt"]) == ("pick", "Play order")
        assert ui.rows().texts() == list(ORDERS)
        assert active(ui) == [current]
        ui.tap_row(label)
        mpd.wait(lambda s: flags(s) == ORDERS[label], what=f"order {label}")
        assert ui.state()["modal"] == 0
        current = label


def test_menu_queue_opens_queue(ui, mpd):
    now_playing(ui, mpd, LONG)
    menu(ui, "Queue")
    assert ui.state()["nav"] == "home>nowplaying>queue"


def test_menu_add_to_playlist(ui, mpd):
    now_playing(ui, mpd, LONG)
    st = menu(ui, "Add to playlist…")
    assert (st["modalk"], st["modalt"]) == ("menu", "Add to playlist")
    ui.row(0)
    assert ui.state()["modalk"] == "text"
    ui.type("Faves")
    assert ui.wait_toast(st["toastn"])["toast"] == 'Added 1 to "Faves"'
    assert mpd.playlist("Faves") == [LONG]
    st = menu(ui, "Add to playlist…")
    ui.tap_row("Faves")
    assert ui.wait_toast(st["toastn"])["toast"] == 'Added 1 to "Faves"'
    assert mpd.playlist("Faves") == [LONG, LONG]


def test_menu_go_to_folder(stack, ui, mpd):
    now_playing(ui, mpd, LONG)
    menu(ui, "Go to folder")
    st = ui.state()
    assert (st["nav"], st["view"]) == ("home>folders", f"{stack.music}/Long")
    assert active(ui) == ["Long Song.flac"]


def test_menu_lyrics_opens_synced_lyrics(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["lyrics"] == 3, what="lyrics found")
    st = menu(ui, "Lyrics")
    assert (st["modalk"], st["cvpage"], st["synced"], st["lyrsrc"]) == (
        "custom",
        1,
        1,
        "LRC file",
    )
    assert st["lyrline"] >= 0
    lines = ui.cmd("lyrics").lines
    assert [tuple(l.split("\t")) for l in lines[1:]] == [
        ("0", "First light on the hill"),
        ("1000", "Second line of dawn"),
        ("2000", "Third line, the end"),
    ]
    ui.back()
    st = ui.state()
    assert (st["modal"], st["cvpage"]) == (0, -1)


def test_lyrics_follow_playback(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["lyrics"] == 3, what="lyrics found")
    menu(ui, "Lyrics")
    assert (
        ui.wait(lambda s: s["lyrline"] >= 1, what="next lyric line")["elapsed"] >= 800
    )
    mpd.cmd("pause 1")
    for sec, line in [(2.5, 2), (1.2, 1), (0, 0)]:
        mpd.cmd(f"seek 0 {sec}")
        ui.wait(lambda s: s["lyrline"] == line, what=f"lyric line {line}")


def test_hold_lyric_line_seeks(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["lyrics"] == 3, what="lyrics found")
    mpd.cmd("pause 1")
    ui.wait(lambda s: s["state"] == PAUSE, what="paused")
    menu(ui, "Lyrics")
    ui.hold(*lyric_line(ui, "Third line, the end"))
    st = mpd.wait(lambda s: float(s["elapsed"]) >= 1.9, what="seek to the third line")
    assert st["state"] == "pause"
    assert abs(float(st["elapsed"]) - 2.0) < 0.05
    assert ui.state()["lyrline"] == 2


def test_empty_queue_shows_nothing_playing(ui):
    ui.goto("nowplaying")
    st = ui.state()
    assert (st["title"], st["qlen"]) == ("", 0)
    # Arc mode bends the title letter by letter (spaces advance only,
    # so they do not appear as dump text).
    assert "Nothingplaying" in "".join(ui.texts()).replace(" ", "")
    menu(ui, "Add to playlist…")
    assert ui.wait_toast(st["toastn"])["toast"] == "Song not in library yet"
    assert ui.state()["modal"] == 0


def test_menu_lyrics_without_lyrics_toasts(ui, mpd):
    now_playing(ui, mpd, LONG)
    n = ui.wait(lambda s: s["lyrics"] == -1, what="lyrics lookup done")["toastn"]
    menu(ui, "Lyrics")
    assert ui.wait_toast(n)["toast"] == "No lyrics for this song"
    assert ui.state()["modal"] == 0


def test_menu_song_info(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["lyrics"] == 3, what="lyrics found")
    st = menu(ui, "Song info")
    assert (st["modalk"], st["modalt"]) == ("info", "Song info")
    info = next(t for t in ui.texts("top") if t.startswith("Title:"))
    for line in [
        "Title: Dawn",
        "Artist: Alpha Band",
        "Album: First Light",
        "Date: 2001",
        "Genre: Rock",
        "Format: 44.1 kHz / 16 bit, mono",
        "Lyrics: synced, LRC file, UTF-8, 3 lines",
        DAWN,
    ]:
        assert line in info.split("\n")


def test_menu_cover_style_sets_setting(stack, ui, mpd, dsys):
    now_playing(ui, mpd, LONG)
    st = menu(ui, "Cover style")
    assert (st["modalk"], st["modalt"]) == ("pick", "Cover")
    assert ui.rows().texts() == ["None", "Static", "Rotating", "Vinyl"]
    assert active(ui) == ["Static"]
    mark = stack.watch.mark()
    ui.tap_row("Vinyl")
    stack.watch.wait("set", lambda kv: kv["key"] == "ui.cover_mode", since=mark)
    assert dsys.get("ui.cover_mode") == "vinyl"
    menu(ui, "Cover style")
    assert active(ui) == ["Vinyl"]


def test_menu_sleep_timer(stack, ui, mpd, dsys):
    now_playing(ui, mpd, LONG)
    st = menu(ui, "Sleep timer")
    assert (st["modalk"], st["modalt"]) == ("pick", "Sleep timer")
    assert ui.rows().texts() == [
        "Off",
        "15 min",
        "30 min",
        "45 min",
        "1 hour",
        "1.5 hours",
        "2 hours",
    ]
    mark = stack.watch.mark()
    ui.tap_row("30 min")
    stack.watch.wait("sleep", lambda kv: kv["left"] == "1800", since=mark)
    assert 1790 <= int(dsys.state()["sleep"]) <= 1800
    menu(ui, "Sleep timer")
    mark = stack.watch.mark()
    ui.tap_row("Off")
    stack.watch.wait("sleep", lambda kv: kv["left"] == "0", since=mark)
    assert dsys.state()["sleep"] == "0"


def test_cover_tap_opens_overlay_and_tap_closes(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["cover"] == 1 and s["lyrics"] == 3, what="cover and lyrics")
    tap(ui, cover(ui))
    st = ui.state()
    assert (st["modalk"], st["cvpage"]) == ("custom", 0)
    ui.tap(180, 180)
    st = ui.state()
    assert (st["modal"], st["cvpage"], st["nav"]) == (0, -1, "home>nowplaying")


def test_overlay_swipe_switches_cover_and_lyrics(ui, mpd):
    now_playing(ui, mpd, DAWN)
    ui.wait(lambda s: s["cover"] == 1 and s["lyrics"] == 3, what="cover and lyrics")
    tap(ui, cover(ui))
    assert ui.state()["cvpage"] == 0
    ui.swipe(300, 180, 60, 180)
    assert ui.state()["cvpage"] == 1
    ui.swipe(60, 180, 300, 180)
    st = ui.state()
    assert (st["modalk"], st["cvpage"]) == ("custom", 0)
    ui.back()
    assert ui.state()["modal"] == 0


def test_cover_tap_without_cover_or_lyrics_does_nothing(ui, mpd):
    now_playing(ui, mpd, LONG)
    st = ui.wait(lambda s: s["lyrics"] == -1, what="lyrics lookup done")
    assert st["cover"] == 0
    tap(ui, cover(ui))
    assert ui.state()["modal"] == 0


def test_rotate_on_cover_seeks(ui, mpd):
    now_playing(ui, mpd, LONG)
    mpd.wait(lambda s: float(s.get("elapsed", 0)) > 0.2, what="playback started")
    ui.rotate(180, 150, 60, -90, 90)
    ahead = float(
        mpd.wait(lambda s: float(s["elapsed"]) > 20, what="seek forward")["elapsed"]
    )
    assert 25 <= ahead <= 39.5
    assert ui.wait(lambda s: s["elapsed"] >= 25000)["elapsed"] <= 40000
    ui.rotate(180, 150, 60, 90, -90)
    back = float(
        mpd.wait(lambda s: float(s["elapsed"]) < ahead - 15, what="seek back")[
            "elapsed"
        ]
    )
    assert back <= 12
    assert ui.state()["title"] == "Long Song"
