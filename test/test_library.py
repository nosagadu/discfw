import os
import re
import shutil

import pytest

from harness.clients import Mpd
from harness.ui import STOP
from harness.util import until

pytestmark = pytest.mark.ui


ROOT = [
    "Search…",
    "Artists",
    "Albums",
    "Songs",
    "Genres",
    "Composers",
    "Years",
    "Recently added",
    "Hi-res",
    "",
    "Scan for changes",
]
VIEW_MENU = ["Play", "Shuffle", "Add to queue", "Add to playlist…"]
ONCE = pytest.mark.stack(settings={"play.order": "once"})


def texts(ui):
    return ui.rows().texts()


def songs_and_headers(ui):
    return [(r.text, r.header) for r in ui.rows().items]


def title_tap(ui):
    t = next(t for t in ui.targets() if t.kind == "label" and t.y < 70)
    ui.tap(t.x, t.y)


def view(ui):
    st = ui.state()
    return st["view"], st["depth"]


def library(ui, *path):
    ui.goto("library")
    for p in path:
        ui.tap_row(p)


def songs(mpd):
    return mpd.records("listallinfo")


def album_artist(r):
    return r.get("AlbumArtist") or r.get("Artist") or ""


def year(date):
    m = re.match(r"\d{4}", date or "")
    return int(m.group()) if m else 0


def albums(mpd):
    out = {}
    for r in mpd.records("listallinfo"):
        if r.get("Album"):
            key = (r["Album"], album_artist(r))
            y = year(r.get("Date"))
            if key not in out or (y and (not out[key] or y < out[key])):
                out[key] = y
    return out


def tag_values(mpd, tag):
    return sorted({v for k, v in mpd.cmd(f"list {tag}") if v})


def find(mpd, expr):
    return sorted(r["file"] for r in mpd.records(f'find "{expr}"'))


def idle_on(stack, what):
    m = Mpd(stack.mpd.path)
    m.connect()
    m.sock.sendall(f"idle {what}\n".encode())
    return m


def idle_changes(m):
    out = []
    while (line := m._line()) != "OK":
        out.append(line)
    m.close()
    return out


def test_root_rows(ui, mpd):
    ui.goto("library")
    assert view(ui) == ("Library", 1)
    rows = ui.rows()
    assert rows.texts() == ROOT
    assert rows[-1].sub == f"{mpd.dict('stats')['songs']} songs"


@pytest.mark.parametrize(
    "label, tag",
    [("Artists", "albumartist"), ("Genres", "genre"), ("Composers", "composer")],
)
def test_tag_view_lists_mpd_values(ui, mpd, label, tag):
    library(ui, label)
    assert view(ui) == (label, 2)
    got = texts(ui)
    assert sorted(got) == tag_values(mpd, tag)
    assert got == sorted(got, key=str.casefold)


def test_artist_view_follows_artist_tag_setting(ui, dsys, mpd):
    library(ui, "Artists")
    first = texts(ui)
    assert "Various Artists" in first and "Zeta Guest" not in first
    assert sorted(first) == tag_values(mpd, "albumartist")
    dsys.set("lib.artist_tag", "artist")

    def by_track_artist():
        ui.back()
        ui.tap_row("Artists")
        t = texts(ui)
        return t if "Zeta Guest" in t else None

    got = until(by_track_artist, "Artists listed by track artist")
    assert "Various Artists" not in got
    assert sorted(got) == tag_values(mpd, "artist")


def test_albums_view_lists_album_artist_pairs(ui, mpd):
    library(ui, "Albums")
    assert view(ui) == ("Albums", 2)
    rows = ui.rows().items
    want = albums(mpd)
    assert sorted((r.text, r.sub.split(" · ")[0]) for r in rows) == sorted(want)
    assert [r.text for r in rows] == sorted((r.text for r in rows), key=str.casefold)
    mixed = [r.sub for r in rows if r.text == "Mixed Bag"]
    assert mixed == ["Alpha Band · 2020", "Beta Duo · 2020", "Gamma Solo · 2020"]


@pytest.mark.stack(settings={"lib.albums_view": "wall"})
def test_albums_wall_opens_the_tapped_album(ui, mpd):
    library(ui, "Albums")
    assert view(ui) == ("Albums", 2)
    want = {name for name, _artist in albums(mpd)}

    def find_cell():
        # Grid cells are not dbg targets (like vlist rows), so find a
        # visible cell label in the tree dump and tap its centre.
        for line in ui.dump():
            if " invisible" in line.split(" text=")[0] or " text=" not in line:
                continue
            m = re.match(r"\s*label (\d+),(\d+) (\d+)x(\d+) text=(.+)", line)
            if m and m.group(5) in want:
                return (
                    int(m.group(1)) + int(m.group(3)) // 2,
                    int(m.group(2)) + int(m.group(4)) // 2,
                    m.group(5),
                )
        return None

    x, y, name = until(find_cell, "an album cell on the wall")
    ui.tap(x, y)
    assert view(ui) == (name, 3)
    assert texts(ui), "track list behind the tapped album is empty"
    ui.back()
    assert view(ui) == ("Albums", 2)


def test_years_view_counts_albums_per_year(ui, mpd):
    per_year = {}
    for y in albums(mpd).values():
        if y:
            per_year[y] = per_year.get(y, 0) + 1
    library(ui, "Years")
    want = [
        (str(y), f"{n} album{'s' if n != 1 else ''}")
        for y, n in sorted(per_year.items(), reverse=True)
    ]
    assert [(r.text, r.right) for r in ui.rows().items] == want
    assert {"1999", "2001", "2005", "2010", "2015", "2018", "2020", "2021"} <= {
        w[0] for w in want
    }
    ui.tap_row("2020")
    assert view(ui) == ("2020", 3)
    assert [(r.text, r.sub) for r in ui.rows().items] == [
        ("Mixed Bag", "Alpha Band · 2020"),
        ("Mixed Bag", "Beta Duo · 2020"),
        ("Mixed Bag", "Gamma Solo · 2020"),
    ]


def test_hires_lists_the_96k_album(ui, mpd):
    hires = sorted(
        {
            r["Album"]
            for r in songs(mpd)
            if r.get("Album") and int(r.get("Format", "0").split(":")[0]) > 48000
        }
    )
    assert hires == ["Studio Master"]
    library(ui, "Hi-res")
    assert texts(ui) == hires
    ui.tap_row("Studio Master")
    assert view(ui) == ("Studio Master", 3)
    assert texts(ui) == ["1. Master"]


def test_recently_added_lists_every_album(ui, mpd):
    library(ui, "Recently added")
    assert view(ui) == ("Recently added", 2)
    assert sorted(texts(ui)) == sorted(a for a, _ in albums(mpd))


@ONCE
def test_songs_view_lists_all_songs_and_plays_from_tap(ui, mpd):
    total = int(mpd.dict("stats")["songs"])
    library(ui, "Songs")
    rows = ui.rows()
    assert (rows[0].text, rows[0].right) == ("Shuffle all", f"{total} songs")
    assert len(rows) == total + 1
    assert {"Dawn", "Long Song", "Снег", "Deep"} <= set(rows.texts())
    ui.tap_row("Morning Road")
    assert ui.state()["nav"] == "home>library>nowplaying"
    assert len(mpd.queue_files()) == total
    assert mpd.current()["Title"] == "Morning Road"
    assert mpd.status()["random"] == "0"


def test_songs_shuffle_all(ui, mpd):
    library(ui, "Songs")
    ui.tap_row("Shuffle all")
    assert ui.state()["nav"] == "home>library>nowplaying"
    st = mpd.wait(lambda s: s["state"] == "play", what="playing")
    assert st["random"] == "1"
    assert int(st["playlistlength"]) == int(mpd.dict("stats")["songs"])


def search(ui, text):
    library(ui, "Search…")
    st = ui.state()
    assert (st["modalk"], st["modalt"]) == ("text", "Search")
    ui.type(text)


def sections(ui):
    out, cur = {}, None
    for r in ui.rows().items:
        if r.header:
            cur = out.setdefault(r.text, [])
        else:
            cur.append(r.text)
    return out


def test_search_shows_artists_albums_and_songs(ui, mpd):
    recs = songs(mpd)
    want = {
        "Artists": sorted(
            {album_artist(r) for r in recs if "a" in album_artist(r).lower()}
        ),
        "Albums": sorted(a for a, _ in albums(mpd) if "a" in a.lower()),
        "Songs": sorted(r["Title"] for r in recs if "a" in r.get("Title", "").lower()),
    }
    search(ui, "a")
    assert view(ui) == ("a", 2)
    got = sections(ui)
    assert list(got) == ["Artists", "Albums", "Songs"]
    assert {k: sorted(v) for k, v in got.items()} == want
    ui.tap_row("Wand")
    assert ui.state()["nav"] == "home>library>nowplaying"
    assert mpd.current()["Title"] == "Wand"
    assert sorted(r["Title"] for r in mpd.queue()) == want["Songs"]


def test_search_omits_empty_sections(ui):
    search(ui, "an")
    assert sections(ui) == {"Artists": ["Alpha Band"], "Songs": ["Wand"]}
    ui.tap_row("Alpha Band")
    assert view(ui) == ("Alpha Band", 3)
    assert texts(ui) == ["First Light", "Second Wind", "Mixed Bag"]


def test_search_with_no_match(ui):
    search(ui, "zzqx")
    st = ui.state()
    assert (st["view"], st["list"]) == ("zzqx", 0)
    assert "Nothing found" in ui.texts()


def test_artist_albums_tracks_and_back(ui):
    library(ui, "Artists", "Alpha Band")
    assert view(ui) == ("Alpha Band", 3)
    assert [(r.text, r.sub) for r in ui.rows().items] == [
        ("First Light", "2001"),
        ("Second Wind", "2005"),
        ("Mixed Bag", "2020"),
    ]
    ui.tap_row("First Light")
    assert view(ui) == ("First Light", 4)
    assert texts(ui) == ["1. Dawn", "2. Morning Road", "3. High Noon", "4. Dusk"]
    for v in [("Alpha Band", 3), ("Artists", 2), ("Library", 1)]:
        ui.back()
        assert view(ui) == v
    ui.back()
    assert ui.state()["nav"] == "home"


def test_album_with_discs_shows_disc_headers(ui):
    library(ui, "Albums", "Twin Peaks")
    assert songs_and_headers(ui) == [
        ("Disc 1", True),
        ("1. Left", False),
        ("2. Right", False),
        ("Disc 2", True),
        ("3. Center", False),
    ]


@ONCE
def test_tap_track_plays_album_from_it(ui, mpd):
    library(ui, "Albums", "First Light")
    ui.tap_row("3. High Noon")
    assert ui.state()["nav"] == "home>library>nowplaying"
    assert mpd.queue_files() == [
        f"Alpha Band/First Light/0{i}.flac"
        for i in ("1 Dawn", "2 Morning Road", "3 High Noon", "4 Dusk")
    ]
    assert mpd.current()["Title"] == "High Noon"


def test_tap_playing_track_continues(ui, mpd):
    library(ui, "Albums", "Long")
    ui.tap_row("1. Long Song")
    ui.wait_nav("nowplaying")
    st = mpd.wait(
        lambda s: s["state"] == "play" and float(s.get("elapsed", 0)) > 1.0,
        what="1 s played",
    )
    ui.back()
    assert [r.text for r in ui.rows().items if r.active] == ["1. Long Song"]
    ui.tap_row("1. Long Song")
    assert ui.state()["nav"] == "home>library>nowplaying"
    now = mpd.status()
    assert now["songid"] == st["songid"]
    assert float(now["elapsed"]) >= float(st["elapsed"])


def test_name_hold_menu_actions(ui, mpd):
    beta = find(mpd, '(AlbumArtist == \\"Beta Duo\\")')
    assert len(beta) == 4
    library(ui, "Artists")
    ui.hold_row("Beta Duo")
    st = ui.state()
    assert (st["modalk"], st["modalt"]) == ("menu", "Beta Duo")
    assert texts(ui) == VIEW_MENU
    ui.tap_row("Add to queue")
    assert ui.wait_toast(st["toastn"])["toast"] == "Added 4 to queue"
    assert sorted(mpd.queue_files()) == beta
    assert mpd.status()["state"] == "stop"
    ui.hold_row("Beta Duo")
    ui.tap_row("Shuffle")
    assert ui.state()["nav"] == "home>library>nowplaying"
    st = mpd.wait(lambda s: s["state"] == "play", what="playing")
    assert (st["random"], sorted(mpd.queue_files())) == ("1", beta)
    mpd.cmd("stop")
    ui.wait(lambda s: s["state"] == STOP, what="stopped in UI")
    ui.back()
    ui.hold_row("Beta Duo")
    ui.tap_row("Play")
    assert ui.state()["nav"] == "home>library>nowplaying"
    st = mpd.wait(lambda s: s["state"] == "play", what="playing")
    assert (st["random"], sorted(mpd.queue_files())) == ("0", beta)


def test_year_hold_menu_adds_the_years_songs(ui, mpd):
    library(ui, "Years")
    ui.hold_row("2005")
    st = ui.state()
    assert (st["modalt"], texts(ui)) == ("2005", VIEW_MENU)
    ui.tap_row("Add to queue")
    assert ui.wait_toast(st["toastn"])["toast"] == "Added 3 to queue"
    assert sorted(mpd.queue_files()) == find(mpd, '(Date starts_with \\"2005\\")')


def test_album_hold_open_folder(stack, ui):
    library(ui, "Albums")
    ui.hold_row("First Light")
    assert texts(ui) == [*VIEW_MENU, "Open folder"]
    ui.tap_row("Open folder")
    st = ui.state()
    assert (st["nav"], st["view"]) == (
        "home>folders",
        f"{stack.music}/Alpha Band/First Light",
    )


def test_song_hold_menu_go_to_album_and_open_folder(stack, ui, mpd):
    library(ui, "Songs")
    ui.hold_row("Dawn")
    st = ui.state()
    assert (st["modalt"], texts(ui)) == (
        "Dawn",
        ["Add to queue", "Add to playlist…", "Open folder", "Go to album"],
    )
    ui.tap_row("Go to album")
    assert view(ui) == ("First Light", 3)
    assert texts(ui)[0] == "1. Dawn"
    ui.hold_row("2. Morning Road")
    assert texts(ui) == ["Add to queue", "Add to playlist…", "Open folder"]
    ui.tap_row("Add to queue")
    assert mpd.queue_files() == ["Alpha Band/First Light/02 Morning Road.flac"]
    ui.hold_row("2. Morning Road")
    ui.tap_row("Open folder")
    st = ui.state()
    assert (st["nav"], st["view"]) == (
        "home>folders",
        f"{stack.music}/Alpha Band/First Light",
    )


def test_add_album_to_new_playlist(ui, mpd):
    library(ui, "Albums")
    ui.hold_row("Twin Peaks")
    ui.tap_row("Add to playlist…")
    st = ui.state()
    assert (st["modalk"], st["modalt"]) == ("menu", "Add to playlist")
    ui.row(0)
    assert ui.state()["modalk"] == "text"
    ui.type("Jazz Night")
    assert ui.wait_toast(st["toastn"])["toast"] == 'Added 3 to "Jazz Night"'
    assert mpd.playlist("Jazz Night") == [
        f"Beta Duo/Twin Peaks/0{i}.ogg" for i in ("1 Left", "2 Right", "3 Center")
    ]


def test_albums_subview_title_menu_plays_the_view(ui, mpd):
    rock = find(mpd, '(Genre == \\"Rock\\")')
    library(ui, "Genres", "Rock")
    assert view(ui) == ("Rock", 3)
    assert [(r.text, r.sub) for r in ui.rows().items] == [
        ("First Light", "Alpha Band · 2001"),
        ("Second Wind", "Alpha Band · 2005"),
    ]
    title_tap(ui)
    st = ui.state()
    assert (st["modalk"], st["modalt"], texts(ui)) == ("menu", "Rock", VIEW_MENU)
    ui.tap_row("Play")
    assert ui.state()["nav"] == "home>library>nowplaying"
    mpd.wait(lambda s: s["state"] == "play", what="playing")
    assert sorted(mpd.queue_files()) == rock


def test_tracks_title_menu_adds_album(ui, mpd):
    library(ui, "Albums", "Second Wind")
    title_tap(ui)
    st = ui.state()
    assert (st["modalt"], texts(ui)) == ("Second Wind", [*VIEW_MENU, "Open folder"])
    ui.tap_row("Add to queue")
    assert ui.wait_toast(st["toastn"])["toast"] == "Added 3 to queue"
    assert mpd.queue_files() == [
        f"Alpha Band/Second Wind/0{i}.mp3" for i in ("1 Gust", "2 Breeze", "3 Gale")
    ]


def test_list_view_titles_have_no_menu(ui):
    library(ui)
    title_tap(ui)
    assert ui.state()["modal"] == 0
    ui.tap_row("Artists")
    title_tap(ui)
    assert ui.state()["modal"] == 0


def test_hold_root_rows_menus(ui, mpd):
    library(ui)
    ui.hold_row("Artists")
    assert ui.state()["modal"] == 0
    ui.hold_row("Hi-res")
    st = ui.state()
    assert (st["modalt"], texts(ui)) == ("Hi-res", VIEW_MENU)
    ui.tap_row("Play")
    assert ui.state()["nav"] == "home>library>nowplaying"
    assert mpd.queue_files() == ["Gamma Solo/Studio Master/01 Master.flac"]


@pytest.mark.stack(copy_music=True)
def test_scan_for_changes_starts_an_update(stack, ui, mpd):
    os.makedirs(f"{stack.music}/New Band")
    shutil.copy(
        f"{stack.music}/Long/Long Song.flac", f"{stack.music}/New Band/Fresh.flac"
    )
    library(ui)
    watch = idle_on(stack, "update")
    n = ui.state()["toastn"]
    ui.tap_row("Scan for changes")
    assert ui.wait_toast(n)["toast"] == "Scanning in background"
    assert "changed: update" in idle_changes(watch)
    mpd.wait_updated()
    assert mpd.records('find file "New Band/Fresh.flac"')
