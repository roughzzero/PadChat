// PadChat's side of the update, after gl/session_update.cpp of the Unofficial Stremio PS5 Port by Sp9nky (GPL-3.0):
// the app installs the update itself (in_place.h) where it can, and otherwise sends the helper (main.cpp) to port 9021.
#include "../src/updater_bridge.h"

#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <memory>
#include <string>
#include <unistd.h>

#include "helper_link.h"
#include "in_place.h"
#include "sha256.h"

extern "C" void console_curl_setup(CURL *easy);

#ifndef PC_HOME // tools/test_updater.sh sets these to folders on a PC
#define PC_HOME "/data/homebrew"
#define PC_WORK "/data/padchat-update"
#define PC_LOG "/data/padchat-update.log"
#define PC_APP "/app0"
#define PC_PROTOCOLS "https"
#endif

namespace
{
const char *const kTitle = "PPSA09999";

void update_log(const std::string &line)
{
    plog("update: %s", line.c_str());
    if (FILE *f = std::fopen(PC_LOG, "a"))
    {
        std::fprintf(f, "[padchat] %s\n", line.c_str());
        std::fclose(f);
    }
}

int ask_helper(const std::string &question, const char *expect, helper::No *no)
{
    std::string program;
    if (FILE *f = std::fopen(PC_APP "/assets/padchat-updater.bin", "rb"))
    {
        char buf[16384];
        for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
            program.append(buf, n);
        std::fclose(f);
    }
    const int fd = helper::ask(program, question, expect, no);
    if (fd < 0)
        update_log("no helper: " + no->why);
    return fd;
}

struct Download
{
    sxu::InPlace *own = nullptr; // or else the helper's connection
    int fd = -1;
    Sha256 hash;
    std::uint64_t got = 0, size = 0;
    std::string pending;
    bool lost = false;
    void (*progress)(unsigned long long) = nullptr;

    bool flush()
    {
        if (pending.empty())
            return true;
        const std::size_t n = pending.size();
        const unsigned char len[4] = {static_cast<unsigned char>(n >> 24), static_cast<unsigned char>(n >> 16),
                                      static_cast<unsigned char>(n >> 8), static_cast<unsigned char>(n)};
        const bool ok = own ? own->write(pending.data(), n) : helper::send_all(fd, len, 4) && helper::send_all(fd, pending.data(), n);
        pending.clear();
        lost = lost || !ok;
        return ok;
    }
    static std::size_t write(char *data, std::size_t s, std::size_t n, void *self)
    {
        Download &d = *static_cast<Download *>(self);
        const std::size_t bytes = s * n;
        if (d.got + bytes > d.size)
            return 0; // more than the release says
        d.hash.add(data, bytes);
        d.got += bytes;
        d.pending.append(data, bytes);
        if (d.progress)
            d.progress(d.got);
        return d.pending.size() < (256u << 10) || d.flush() ? bytes : 0;
    }
};

CURLcode fetch(const char *url, const char *ca_file, Download &d, long *status)
{
    CURL *c = curl_easy_init();
    if (!c)
        return CURLE_FAILED_INIT;
    console_curl_setup(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, PC_PROTOCOLS);
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, PC_PROTOCOLS);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Download::write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &d);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "PadChat");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 100L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    if (access(ca_file, R_OK) == 0)
        curl_easy_setopt(c, CURLOPT_CAINFO, ca_file);
    const CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, status);
    curl_easy_cleanup(c);
    return rc;
}
} // namespace

extern "C" int pc_update_install(const char *url, const char *sha256_hex, const char *version, unsigned long long size,
                                 const char *ca_file, void (*progress)(unsigned long long), char *err, size_t cap)
{
    int fd = -1;
    const auto fail = [&](const std::string &why) {
        if (fd >= 0)
            close(fd);
        update_log("failed: " + why);
        std::snprintf(err, cap, "%s", why.c_str());
        return PC_UPDATE_FAILED;
    };
    update_log("installing " + std::string(version) + ", " + std::to_string(size) + " bytes");
    // Say this here: the helper would refuse it too, but only if a loader is running.
    if (const std::string why = sxu::update_blocker(PC_HOME, kTitle); starts_with(why, "Two copies"))
        return fail(why);
    auto own = std::make_unique<sxu::InPlace>(PC_HOME, PC_WORK, PC_LOG, kTitle, PC_APP "/eboot.bin");
    if (const std::string why = own->begin(); why == sxu::kBusy)
        return fail(why);
    else if (!why.empty())
    {
        update_log("not by the app itself: " + why);
        own.reset();
        helper::No no;
        char head[900];
        std::snprintf(head, sizeof head, "SXU2\n%s\n%ld\n%llu\n%s\n%s\n", kTitle, static_cast<long>(getpid()), size, sha256_hex, version);
        fd = ask_helper(head, "ready", &no);
        if (fd < 0)
            return fail(no.why);
    }
    else
        update_log("the app installs it itself");

    Download d;
    d.own = own.get();
    d.fd = fd;
    d.size = size;
    d.progress = progress;
    long status = 0;
    const CURLcode rc = fetch(url, ca_file, d, &status);
    if (rc != CURLE_OK || !d.flush() || d.lost)
        return fail(d.lost ? "The update could not be saved. Is there enough free space?"
                           : "The download failed (" + std::string(curl_easy_strerror(rc)) + ", " + std::to_string(status) + ").");
    if (d.got != size || d.hash.finish() != sha256_hex)
        return fail("The download arrived damaged. Please try again.");
    update_log("size and SHA-256 match");

    if (own)
    {
        std::string error = own->unpack();
        if (error.empty())
            error = own->swap();
        if (!error.empty())
            return fail(error);
        update_log("updated to " + std::string(version) + " by the app itself");
        return PC_UPDATE_RESTART;
    }
    const unsigned char end[4] = {0, 0, 0, 0};
    std::string line;
    if (!helper::send_all(fd, end, 4) || !helper::read_line(fd, &line, 300))
        return fail("The helper stopped. Please try again.");
    if (line != "staged")
        return fail(starts_with(line, "fail ") ? line.substr(5) : "The new version could not be prepared.");
    if (!helper::send_all(fd, "apply\n", 6) || !helper::read_line(fd, &line) || line != "applying")
        return fail("The helper did not start the update.");
    update_log("the helper installs it once the app has closed");
    return PC_UPDATE_CLOSE; // fd stays open: the helper waits for the app to end
}

extern "C" void pc_update_refresh(void)
{
    helper::No no;
    const int fd = ask_helper(std::string("SXR1\n") + kTitle + "\n", "refreshed", &no);
    if (fd >= 0)
        close(fd);
}
