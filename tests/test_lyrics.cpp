#include "lyrics/lyrics_report.h"
#include "lyrics/lyrics_sources.h"
#include "lyrics/lyrics_text.h"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace allplay;
using namespace allplay::lyrics;

constexpr size_t mid = ALLPLAY_LYRICS_AROUND, last = ALLPLAY_LYRICS_LINES - 1;
// The current line of what is shown in that state, and those around it. Without lyrics it is the last one.
static bool is(const Shown& s, int state, const char* before, const char* now, const char* after) {
    if (state != ALLPLAY_LYRICS_TIMED) return s.state == state && s.lines[last - 1] == before && s.lines[last] == now && !*after;
    return s.state == state && s.lines[mid - 1] == before && s.lines[mid] == now && s.lines[mid + 1] == after;
}
constexpr int timed = ALLPLAY_LYRICS_TIMED, searching = ALLPLAY_LYRICS_SEARCHING, phone = ALLPLAY_LYRICS_PHONE;

static NowPlaying playing(const char* title, const char* artist, uint32_t elapsed, uint64_t at, uint32_t duration = 60000) {
    NowPlaying n;
    n.title = title;
    n.artist = artist;
    n.durationMs = duration;
    n.playback = NowPlaying::Playback::Playing;
    n.hasElapsed = true;
    n.elapsedMs = elapsed;
    n.elapsedAtMs = at;
    return n;
}

static void text() {
    assert(simplify("沒有人能訴說") == "没有人能诉说");
    assert(simplify("愛してる") == "愛してる"); // Japanese stays
    assert(normalize("Love Story (Taylor’s Version)") == "lovestorytaylorsversion");
    assert(normalize("你 眼神能夠，為我！") == normalize("你眼神能够为我"));
    assert(normalize("ＡＢＣ") == "abc");
    assert(percentEncode("a b&五") == "a%20b%26%E4%BA%94");
    const auto urls = searches({"洋葱 (Live)", "五月天/丁当", 275700});
    assert(urls.size() == 3 && urls[0].find("/get?") != std::string::npos);
    assert(urls[0].find("&duration=276") != std::string::npos);
    assert(urls[0].find("artist_name=%E4%BA%94%E6%9C%88%E5%A4%A9") != std::string::npos);
    assert(urls[2].find("Live") == std::string::npos);
    assert(searches({"Song", "", 0}).empty());
}

static void lrc() {
    const auto l = parseLrc("[ar:Somebody]\n[00:10.00] 上半句詞 下半句詞\n[00:20.50][00:40.50]Chorus line here\r\n"
                            "[00:30.00]\n[00:32.00] after a short gap\n[bad] x\n[00:44.00]\n[00:55.00] end\n");
    assert(l.size() == 7);
    assert(l[0].ms == 10000 && l[0].text == "上半句词" && l[0].exact);
    assert(l[1].text == "下半句词" && !l[1].exact && l[1].ms > 10000 && l[1].ms < 20500);
    assert(l[2].ms == 20500 && l[2].text == "Chorus line here");
    assert(l[3].text == "after a short gap");       // 2 s of silence are no interlude
    assert(l[4].ms == 40500 && l[5].text.empty()); // 11 s are
    assert(l[6].text == "end");
    assert(parseLrc("").empty() && parseLrc("plain words\n").empty());
}

static std::string row(const char* title, const char* artist, const char* duration, const char* words) {
    return std::string("{\"id\":1,\"trackName\":\"") + title + "\",\"artistName\":\"" + artist + "\",\"duration\":" +
           duration + ",\"instrumental\":false,\"plainLyrics\":null,\"syncedLyrics\":" + words + "}";
}

static void matching() {
    const char* a = "\"[00:01.00] first words\\n[00:05.00] second \\u8a9e\"";
    const char* b = "\"[00:02.00] other words\\n[00:06.00] more\"";
    const Song song{"洋葱", "五月天", 276000};
    int n = 0;
    auto l = choose("[" + row("洋蔥", "五月天", "274.1", b) + "," + row("洋葱", "五月天", "276.0", a) + "]", song, &n);
    assert(n == 2 && l.size() == 2 && l[0].text == "first words" && l[1].text == "second 语");
    assert(choose(row("洋葱", "五月天", "276.0", a), song).size() == 2); // the exact answer is no list
    assert(choose(R"({"message":"Failed","statusCode":404})", song).empty());
    // No lyrics are better than wrong ones.
    assert(choose("[" + row("洋葱", "五月天", "280", a) + "]", song).empty());
    assert(choose("[" + row("洋葱", "杨宗纬", "276", a) + "]", song).empty());
    assert(choose("[" + row("洋葱头", "五月天", "276", a) + "]", song).empty());
    assert(choose("[" + row("洋葱", "五月天", "276", "null") + "]", song).empty());
    assert(choose("[" + row("洋葱", "五月天", "276", a) + "]", {"洋葱", "五月天", 0}).empty());
    assert(choose("[" + row("洋葱 (Live)", "五月天", "276", a) + "]", song).size() == 2);
    assert(choose("[" + row("洋葱", "五月天 & 丁当", "276", a) + "]", song).size() == 2);
    for (const char* bad : {"", "[", "[]", "{}", "[{\"trackName\":\"x", "[{\"a\":\"\\u12", "<html>", "[{\"a\":{}}]"})
        assert(choose(bad, song).empty());
}

static std::vector<Line> song() {
    return parseLrc("[00:10.00] line one\n[00:15.00] line two\n[00:20.00] chorus here\n[00:25.00] line four\n"
                    "[00:45.00] chorus here\n[00:50.00] the end\n");
}

// The title is the song, as most players send it.
static void plainPlayer() {
    Engine e;
    e.update(report(playing("Song", "Artist", 0, 1000)), 1000);
    assert(!e.wanted(1500));                 // the title might still turn out to be a line
    const auto w = e.wanted(2000);
    assert(w && w->title == "Song" && w->artist == "Artist" && w->durationMs == 60000);
    assert(!e.wanted(3000));                 // once per song
    assert(is(e.lines(3000, 0), searching, "", "", "") && e.lines(3000, 0).song == "Song · Artist");
    e.found({"Other", "Artist", 0}, song(), 3000);
    assert(e.lines(3000, 0).state == searching); // late answer for another song
    e.found(*w, song(), 3000);
    assert(is(e.lines(3000, 0), timed, "", "Song · Artist", "line one"));
    assert(e.lines(3000, 0).lines[mid + 3] == "chorus here");
    assert(is(e.lines(11000, 0), timed, "", "line one", "line two"));
    assert(e.lines(26500, 0).lines[mid - 3] == "line one" && e.lines(26500, 0).lines[mid + 3] == "");
    assert(e.lines(16500, 0).lines[mid] == "line two");
    assert(e.lines(16500, 1000).lines[mid] == "line one"); // later
    assert(e.lines(15500, -1000).lines[mid] == "line two"); // earlier
    assert(is(e.lines(58000, 0), timed, "chorus here", "the end", ""));

    auto n = playing("Song", "Artist", 16000, 17000);
    n.playback = NowPlaying::Playback::Paused;
    e.update(report(n), 17000);
    assert(e.lines(21000, 0).lines[mid] == "line two"); // stands still
    assert(e.lines(22000, 0) == Shown{});       // hidden after 5 s
    e.update(report(playing("Song", "Artist", 16000, 30000)), 30000);
    assert(e.lines(30000, 0).lines[mid] == "line two");
    e.update(report(playing("Song", "Artist", 50500, 31000)), 31000); // seek
    assert(e.lines(31000, 0).lines[mid] == "the end");
    e.update(report(playing("Next", "Artist", 0, 32000)), 32000);
    assert(e.lines(32000, 0) == Shown{});
    e.clear();
    assert(e.lines(33000, 0) == Shown{} && !e.wanted(99000));
}

// Every sung line arrives as the title, "song · artist" as the artist.
static void linePlayer() {
    Engine e;
    e.update(report(playing("line one", "Song · Artist", 9000, 1000)), 1000); // clock 1 s behind
    const auto w = e.wanted(1000);
    assert(w && w->title == "Song" && w->artist == "Artist");
    assert(is(e.lines(1000, 0), searching, "", "line one", "")); // the phone's line until the answer
    e.update(report(playing("line two", "Song · Artist", 9000, 1000)), 6000);
    assert(!e.wanted(6000));
    assert(is(e.lines(6000, 0), searching, "line one", "line two", ""));
    e.found(*w, song(), 6000);
    assert(is(e.lines(6100, 0), timed, "line one", "line two", "chorus here"));
    e.update(report(playing("chorus here", "Song · Artist", 9000, 1000)), 11000);
    assert(is(e.lines(11000, 0), timed, "line two", "chorus here", "line four")); // the near one
    assert(e.lines(15900, 0).lines[mid] == "chorus here" && e.lines(16800, 0).lines[mid] == "line four"); // runs on
    e.update(report(playing("words nobody knows", "Song · Artist", 9000, 1000)), 17000);
    assert(e.lines(17000, 0).lines[mid] == "line four"); // the clock carries on
    // Another song.
    e.update(report(playing("new words", "Other · Artist", 0, 20000)), 20000);
    assert(is(e.lines(20000, 0), phone, "", "new words", "") && e.wanted(20000)->title == "Other");
    e.found({"Other", "Artist", 0}, {}, 20000); // nothing found: the phone's own lines
    e.update(report(playing("more words", "Other · Artist", 0, 20000)), 24000);
    assert(is(e.lines(23900, 0), ALLPLAY_LYRICS_MISSING, "new words", "more words", ""));
    assert(is(e.lines(24000, 0), phone, "new words", "more words", "")); // shown long enough
    for (const char* line : {"third", "fourth", "fifth"}) e.update(report(playing(line, "Other · Artist", 0, 20000)), 31000);
    const auto all = e.lines(31000, 0);
    assert(is(all, phone, "fourth", "fifth", "") && all.lines[last - 2] == "third" && all.lines[last - 3] == "more words" &&
           all.lines[last - 4] == "new words" && all.lines[last - 5].empty());
    for (const char* line : {"sixth", "seventh", "eighth", "ninth", "tenth", "eleventh", "twelfth"}) e.update(report(playing(line, "Other · Artist", 0, 20000)), 32000);
    assert(e.lines(32000, 0).lines[0] == "more words" && e.lines(32000, 0).lines[last] == "twelfth"); // the oldest goes
}

// Name first, length and position a moment later.
static void lateDetails() {
    Engine e;
    e.update(report(playing("words", "First · Artist", 30000, 1000, 200000)), 1000);
    assert(e.wanted(1000)->durationMs == 200000);
    e.update(report(playing("line one", "Song · Artist", 30000, 1000, 200000)), 90000); // still the old numbers
    const auto early = e.wanted(90000);
    assert(early && early->title == "Song" && early->durationMs == 200000);
    e.update(report(playing("line one", "Song · Artist", 9500, 90300, 60000)), 90300);
    e.found(*early, {}, 90300);
    const auto w = e.wanted(90300);
    assert(w && w->durationMs == 60000);
    assert(e.lines(90300, 0).state == searching);
    e.found(*w, song(), 90400);
    assert(is(e.lines(91500, 0), timed, "", "line one", "line two"));
}

// A player without lines: say that there are none, then get out of the way.
static void nothingFound() {
    for (const int why : {ALLPLAY_LYRICS_MISSING, ALLPLAY_LYRICS_OFFLINE, ALLPLAY_LYRICS_INSTRUMENTAL}) {
        Engine e;
        e.update(report(playing("Song", "Artist", 0, 1000)), 1000);
        assert(e.lines(1500, 0) == Shown{});
        const auto w = e.wanted(2000);
        e.found(*w, {}, 3000, why);
        assert(is(e.lines(6900, 0), why, "", "", ""));
        assert(e.lines(7000, 0).state == ALLPLAY_LYRICS_QUIET);
        e.found(*w, song(), 20000); // a later attempt
        assert(e.lines(20000, 0).state == timed);
    }
}

static void netease() {
    const Song song{"洋葱 (Live)", "五月天/丁当", 276000};
    const auto urls = neteaseSearches(song);
    assert(urls.size() == 2 && urls[0].rfind("https://music.163.com/api/search/get?", 0) == 0);
    assert(urls[0].find("Live") != std::string::npos && urls[1].find("Live") == std::string::npos);
    assert(neteaseSearches({"Song", "Artist", 0}).size() == 1 && neteaseSearches({"Song", "", 0}).empty());
    const auto track = [](const char* id, const char* name, const char* artist, const char* ms) {
        return std::string("{\"album\":{\"name\":\"x\",\"artist\":{\"id\":0,\"alias\":[]},\"id\":5},\"duration\":") + ms +
               ",\"artists\":[{\"name\":\"Guest\",\"id\":1},{\"id\":2,\"name\":\"" + artist + "\"}],\"name\":\"" + name +
               "\",\"alias\":[\"a\"],\"id\":" + id + "}";
    };
    const auto answer = [&](const std::string& songs, const char* code = "200") {
        return "{\"result\":{\"songs\":[" + songs + "],\"songCount\":3},\"code\":" + code + "}";
    };
    int n = 0;
    const auto ids = neteaseMatches(answer(track("11", "洋葱", "五月天", "275000") + "," + track("12", "洋葱 (Live)", "五月天", "277000") + "," +
                                           track("13", "洋葱", "杨宗纬", "276000") + "," + track("14", "洋葱", "五月天", "290000")), song, &n);
    assert(ids && n == 4 && *ids == (std::vector<std::string>{"12", "11"}));
    assert(neteaseMatches(answer(""), song)->empty() && neteaseMatches("{\"result\":{},\"code\":200}", song)->empty());
    assert(neteaseMatches(answer(track("\"1&x=2\"", "洋葱 (Live)", "五月天", "276000")), song)->empty()); // no number
    assert(!neteaseMatches(answer("", "-460"), song)); // refused
    std::string deep = "{\"result\":";
    for (int i = 0; i < 100000; ++i) deep += "[";
    for (const std::string& bad : {std::string(), std::string("<html>"), std::string("{\"result\":{\"songs\":[{"), deep})
        assert(!neteaseMatches(bad, song) && !neteaseChoose(bad));
    assert(neteaseWords("12") == "https://music.163.com/api/song/lyric?lv=1&id=12");

    const auto words = neteaseChoose("{\"sgc\":false,\"lrc\":{\"version\":1,\"lyric\":\"[00:00.000] 作词 : 某人\\n[00:01.000] 作曲 : 某人/另一人\\n"
        "[00:02.00]Produced by：Somebody\\n[00:14.980]他說：你好\\n[00:23.880]second\\n\"},\"code\":200}");
    assert(words && !words->instrumental && words->lines.size() == 2);
    assert(words->lines[0].ms == 14980 && words->lines[0].text == "他说：你好"); // a colon is no credit
    const auto none = neteaseChoose("{\"pureMusic\":true,\"lrc\":{\"lyric\":\"\"},\"code\":200,\"briefDesc\":null}");
    assert(none && none->instrumental && none->lines.empty());
    const auto missing = neteaseChoose("{\"uncollected\":true,\"lrc\":{\"lyric\":\"\"},\"code\":200}");
    assert(missing && !missing->instrumental && missing->lines.empty());
}

// A dot in a name is not a separator.
static void dottedName() {
    Engine e;
    e.update(report(playing("Beat It", "迈克尔·杰克逊", 0, 1000)), 1000);
    assert(!e.wanted(5000));
    const auto w = e.wanted(7000);
    assert(w && w->title == "Beat It" && w->artist == "迈克尔·杰克逊");
}

static void soda() {
    const Song song{"洋葱 (Live)", "五月天/丁当", 276000};
    const auto urls = sodaSearches(song);
    assert(urls.size() == 2 && urls[0].rfind("https://api-vehicle.volcengine.com/", 0) == 0);
    const auto track = [](const char* id, const char* name, const char* artist, const char* seconds) {
        return std::string("{\"item_id\":\"") + id + "\",\"title\":\"" + name + "\",\"qishui_label_info\":{\"a\":[1]},"
            "\"author_info\":{\"id\":1,\"name\":\"" + artist + "\"},\"duration\":" + seconds + "}";
    };
    const auto answer = [&](const std::string& songs, const char* code = "0") {
        return std::string("{\"errno\":") + code + ",\"msg\":\"\",\"data\":{\"has_more\":true,\"list\":[" + songs + "]}}";
    };
    int n = 0;
    const auto ids = sodaMatches(answer(track("6984822027890722829", "洋葱", "五月天", "275") + "," +
        track("12", "洋葱 (Live)", "五月天", "277") + "," + track("13", "洋葱（Cover 五月天）", "某人", "276") + "," +
        track("1&x=2", "洋葱 (Live)", "五月天", "276")), song, &n);
    assert(ids && n == 4 && *ids == (std::vector<std::string>{"12", "6984822027890722829"}));
    assert(sodaMatches("{\"errno\":0,\"data\":null}", song)->empty() && !sodaMatches(answer("", "7"), song));
    for (const char* bad : {"", "<html>", "{}", "{\"errno\":0,\"data\":{\"list\":[{"}) assert(!sodaMatches(bad, song) && !sodaChoose(bad));
    assert(sodaWords("12").find("track_id=12") != std::string::npos);
    const auto words = sodaChoose("{\"status_info\":{},\"lyric\":{\"type\":\"krc\",\"content\":\"[0,900]<0,300,0>作<300,300,0>词：某人\\n"
        "[15525,3640]<0,210,0>他<210,340,0>說 <550,9,0>a<b\\n[19315,3370]<0,400,0>Hello <400,490,0>world\"},\"seo_track\":{}}");
    assert(words && words->lines.size() == 2 && words->lines[0].ms == 15525 && words->lines[0].text == "他说 a<b");
    assert(words->lines[1].ms == 19315 && words->lines[1].text == "Hello world");
    assert(sodaChoose("{\"seo_track\":{},\"lyric\":null}")->lines.empty());
}

static void sameSong() {
    // The length follows the name: the phone's line stays, the question is asked again.
    Engine e;
    auto n = playing("a one", "A · Artist", 50000, 1000);
    e.update(report(n), 1000);
    n.title = "b one";
    n.artist = "B · Artist";
    e.update(report(n), 10000);
    assert(e.wanted(10000));
    n.durationMs = 200000;
    n.elapsedMs = 300;
    n.elapsedAtMs = 10300;
    e.update(report(n), 10300);
    auto q = e.wanted(10300);
    assert(q && q->title == "B" && q->durationMs == 200000);
    assert(is(e.lines(10400, 0), searching, "", "b one", ""));
    // A seek to the start, or another number, keeps the lyrics of the song.
    e.found(*q, song(), 10500);
    n.elapsedMs = 30000;
    n.elapsedAtMs = 40000;
    e.update(report(n), 40000);
    n.title = "b two";
    n.elapsedMs = 100;
    n.elapsedAtMs = 41000;
    n.trackId = 9;
    e.update(report(n), 41000);
    n.title = "b three";
    n.trackId = 10;
    e.update(report(n), 42000);
    assert(!e.wanted(60000) && e.lines(42000, 0).state == timed);
    // A player that gives every line its own number.
    Engine f;
    n = playing("first line", "Song", 5000, 1000);
    n.app = "网易云音乐";
    n.album = "Artist";
    n.trackId = 1;
    f.update(report(n), 1000);
    n.title = "second line";
    n.trackId = 2;
    n.elapsedMs = 9000;
    n.elapsedAtMs = 5000;
    f.update(report(n), 5000);
    q = f.wanted(5000);
    assert(q && q->title == "Song" && q->artist == "Artist");
    n.title = "third line";
    n.trackId = 3;
    n.elapsedMs = 14000;
    n.elapsedAtMs = 10000;
    f.update(report(n), 10000);
    assert(!f.wanted(30000) && is(f.lines(10000, 0), searching, "second line", "third line", ""));
}

static void liveMetadata() {
    for (const uint64_t id : {0, 51}) {
        Engine e;
        auto n = playing("first line", "Song", 4500, 1000);
        n.app = "网易云音乐";
        n.album = "Artist";
        n.trackId = id;
        e.update(report(n), 1000);
        assert(!e.wanted(2000));
        n.elapsedMs = 7500;
        n.elapsedAtMs = 3990;
        e.update(report(n), 3990); // iAP2 sent the position first
        n.title = "second line";
        e.update(report(n), 4000);
        const auto q = e.wanted(4000);
        assert(q && q->title == "Song" && q->artist == "Artist");
        assert(is(e.lines(4000, 0), searching, "first line", "second line", ""));
        e.found(*q, {}, 4200);
        n.title = "third line";
        e.update(report(n), 9000);
        assert(!e.wanted(20000) && is(e.lines(9000, 0), phone, "second line", "third line", ""));
        n.title = "new track";
        n.trackId = id ? id + 1 : 0;
        n.elapsedMs = 0;
        n.elapsedAtMs = 10000;
        e.update(report(n), 10000);
        assert(e.lines(10000, 0) == Shown{});
        auto next = e.wanted(18000);
        assert(next && next->title == "new track");
        e.found(*q, song(), 18000);
        assert(e.lines(18000, 0).state == searching);
    }
    for (const char* artist : {"Song - Artist", "Song — Artist", "Song | Artist", "Song·Artist"}) {
        Engine e;
        auto n = playing("first line", artist, 8000, 1000);
        n.trackId = 12;
        e.update(report(n), 1000);
        n.title = "next line";
        e.update(report(n), 3000);
        auto q = e.wanted(3000);
        assert(q && q->title == "Song" && q->artist == "Artist");
        assert(is(e.lines(3000, 0), searching, "first line", "next line", ""));
        n.title = "another line";
        e.update(report(n), 4000);
        assert(!e.wanted(20000));
    }
    for (const char* artist : {"Song", "Artist - Song", "Artist"}) {
        Engine e;
        auto n = playing("Song", "Artist", 0, 1000);
        n.trackId = 42;
        n.album = "Artist";
        e.update(report(n), 1000);
        auto q = e.wanted(2200);
        assert(q);
        e.found(*q, song(), 2500);
        n.artist = artist;
        n.title = "line one";
        e.update(report(n), 11000);
        n.title = "line two";
        e.update(report(n), 16000);
        assert(!e.wanted(20000) && e.lines(16000, 0).song == "Song · Artist");
        assert(e.lines(16000, 0).state == timed);
    }
    Engine e;
    auto n = playing("Ordinary", "Run-DMC", 8000, 1000);
    n.trackId = 12;
    e.update(report(n), 1000);
    auto q = e.wanted(2000);
    assert(q && q->artist == "Run-DMC");
    n.title = "Different";
    n.durationMs += 4000;
    e.update(report(n), 3000);
    auto next = e.wanted(10000);
    assert(next && next->title == "Different" && next->artist == "Run-DMC");
}

// The same pause and seeks with a player that sends every line as the title.
static void linePlayerStops() {
    Engine e;
    auto n = playing("line one", "Song · Artist", 10200, 1000);
    e.update(report(n), 1000);
    e.found(*e.wanted(1000), song(), 1000);
    assert(e.lines(1000, 0).lines[mid] == "line one");
    n.playback = NowPlaying::Playback::Paused;
    e.update(report(n), 3000);
    assert(e.lines(7900, 0).lines[mid] == "line one"); // stands still, although line two is due
    assert(e.lines(8000, 0) == Shown{});
    n.playback = NowPlaying::Playback::Playing;
    e.update(report(n), 60000);
    assert(e.lines(60000, 0).lines[mid] == "line one");
    assert(e.lines(63200, 0).lines[mid] == "line one"); // due, but the phone gets 0.7 s to say so
    assert(e.lines(63800, 0).lines[mid] == "line two"); // the pause does not count
    // Ahead, where the chorus comes a second time. The new line follows the position.
    n.elapsedMs = 45500;
    n.elapsedAtMs = 64000;
    e.update(report(n), 64000);
    assert(e.lines(64000, 0).lines[mid] == "chorus here" && e.lines(64000, 0).lines[mid + 1] == "the end");
    n.title = "chorus here";
    e.update(report(n), 64200);
    assert(e.lines(64200, 0).lines[mid + 1] == "the end");
    // And back, also to the start, with the same lyrics.
    n.elapsedMs = 17000;
    n.elapsedAtMs = 65000;
    e.update(report(n), 65000);
    assert(e.lines(65000, 0).lines[mid] == "line two");
    n.title = "line two";
    e.update(report(n), 65100);
    assert(is(e.lines(65100, 0), timed, "line one", "line two", "chorus here"));
    n.elapsedMs = 0;
    n.elapsedAtMs = 66000;
    e.update(report(n), 66000);
    assert(e.lines(66000, 0).lines[mid + 1] == "line one" && !e.wanted(90000));
}

// What the phone really sends: only the fields that changed. A line must not
// take the artist, the length or the position of the song with it.
static void partialMessages() {
    using core::iap2::Params;
    NowPlayingTracker phone;
    Engine e;
    const auto send = [&](const Params& item, const Params& playback, uint64_t ms) {
        assert(phone.receive(Params().group(0, item).group(1, playback).encode(), ms));
        e.update(report(phone.state()), ms);
    };
    send(Params().str(1, "line one").u32(4, 60000).str(12, "Song · Artist"), Params().u8(0, 1).u32(1, 10200), 1000);
    const auto w = e.wanted(1000);
    assert(w && w->title == "Song" && w->artist == "Artist" && w->durationMs == 60000);
    e.found(*w, song(), 1200);
    send(Params().str(1, "line two"), {}, 6000);
    assert(!e.wanted(20000) && is(e.lines(6000, 0), timed, "line one", "line two", "chorus here"));
    send({}, Params().u8(0, 2), 7000); // paused
    assert(e.lines(11000, 0).lines[mid] == "line two" && e.lines(12000, 0) == Shown{});
    send({}, Params().u8(0, 1), 20000);
    assert(e.lines(20000, 0).lines[mid] == "line two");
    send(Params().str(1, "first words").str(12, "Other · Artist"), {}, 21000);
    assert(e.lines(21000, 0).lines[last] == "first words" && e.wanted(21000)->title == "Other");
}

int main(int argc, char** argv) {
    text();
    lrc();
    matching();
    plainPlayer();
    linePlayer();
    linePlayerStops();
    partialMessages();
    lateDetails();
    dottedName();
    liveMetadata();
    nothingFound();
    netease();
    soda();
    sameSong();
    if (argc == 5) { // test-lyrics answer.json title artist seconds
        std::ifstream f(argv[1]);
        const std::string json{std::istreambuf_iterator<char>(f), {}};
        int n = 0;
        const auto l = choose(json, {argv[2], argv[3], uint32_t(atoi(argv[4]) * 1000)}, &n);
        std::printf("%d candidates, %zu lines\n", n, l.size());
        for (size_t i = 0; i < l.size() && i < 4; ++i)
            std::printf("%6u %d %zu bytes\n", l[i].ms, l[i].exact, l[i].text.size());
    }
    std::puts("lyrics ok");
}
