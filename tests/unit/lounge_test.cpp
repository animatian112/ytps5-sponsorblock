// youtube-tv - Cast from the phone: the lounge stream's chunks and the TV code.
// Copyright (C) 2026 SponsorBlock for PS5 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yt/lounge.hpp"

#include "core/save_file.hpp"
#include "http_stub.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

TEST(Lounge, SplitsCompleteChunksAndKeepsTheRest)
{
    std::string buffer = "11\n[[1,[\"a\"]]]14\n[[2,[\"noop\"]";
    std::vector<std::string> chunks = yt::take_lounge_chunks(buffer);
    ASSERT_EQ(chunks.size(), 1u);
    EXPECT_EQ(chunks[0], "[[1,[\"a\"]]]");
    EXPECT_EQ(buffer, "14\n[[2,[\"noop\"]");
    buffer += "]]";
    chunks = yt::take_lounge_chunks(buffer);
    ASSERT_EQ(chunks.size(), 1u);
    EXPECT_EQ(chunks[0], "[[2,[\"noop\"]]]");
    EXPECT_TRUE(buffer.empty());
}

TEST(Lounge, CountsLengthsInUtf16Units)
{
    // "é" is one unit in two bytes, the emoji two units in four bytes.
    std::string buffer = "5\n\"\xC3\xA9\xF0\x9F\x98\x80\"3\nabc";
    const std::vector<std::string> chunks = yt::take_lounge_chunks(buffer);
    ASSERT_EQ(chunks.size(), 2u);
    EXPECT_EQ(chunks[0], "\"\xC3\xA9\xF0\x9F\x98\x80\"");
    EXPECT_EQ(chunks[1], "abc");
}

TEST(Lounge, StartsStoppedWithoutACode)
{
    yt::Lounge lounge("/nonexistent", "Test");
    EXPECT_FALSE(lounge.running());
    EXPECT_TRUE(lounge.status().code.empty());
    EXPECT_TRUE(lounge.take_commands().empty());
}

TEST(Lounge, RefusalExcerptIsOneShortPrintableLine)
{
    EXPECT_EQ(yt::lounge_refusal_excerpt("  Forbidden\r\n\n  for this   screen \n"),
              "Forbidden for this screen");
    const std::string garbled = std::string("a\x01") + "b\xC3\xA9" + "c";
    EXPECT_EQ(yt::lounge_refusal_excerpt(garbled), "abc");
    EXPECT_EQ(yt::lounge_refusal_excerpt(std::string(500, 'x')).size(), 160u);
    EXPECT_EQ(yt::lounge_refusal_excerpt("ab cd", 4), "ab c");
    EXPECT_EQ(yt::lounge_refusal_excerpt("abcd efg", 4), "abcd");
    EXPECT_EQ(yt::lounge_refusal_excerpt(""), "");
}

namespace
{

// What the canned cast service saw: which screen ids it handed out and which
// codes it was asked for. Shared, because a worker can outlive its test by a
// moment.
struct CastService
{
    std::atomic<int> new_ids{0};
    std::atomic<int> code_asks{0};
    std::string refused_id; // codes for this screen id get a 403
};

void answer_as(const std::shared_ptr<CastService> &service)
{
    hui::testing::HttpStub::instance().set_handler(
        [service](const yt::http::Request &request)
        {
            yt::http::Response response;
            response.status = 200;
            if (request.url.find("/pairing/generate_screen_id") != std::string::npos)
            {
                ++service->new_ids;
                response.body = "fresh-screen\n";
            }
            else if (request.url.find("/pairing/get_lounge_token_batch") != std::string::npos)
                response.body = "{\"screens\":[{\"loungeToken\":\"tok\"}]}";
            else if (request.url.find("/pairing/get_pairing_code") != std::string::npos)
            {
                ++service->code_asks;
                if (request.body.find("screen_id=" + service->refused_id + "&") !=
                    std::string::npos)
                {
                    response.status = 403;
                    response.body = "<html>Forbidden</html>";
                }
                else
                    response.body = "123456789012";
            }
            else
                response.status = 400; // no session: the worker backs off
            return response;
        });
}

// Waits up to 5 s for the worker to settle the code one way or the other.
yt::Lounge::Status settled(const yt::Lounge &lounge)
{
    for (int i = 0; i < 500; ++i)
    {
        const yt::Lounge::Status status = lounge.status();
        if (!status.code.empty() || !status.error.empty())
            return status;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return lounge.status();
}

void finish(yt::Lounge &lounge)
{
    lounge.stop();
    // The worker notices the stop within 100 ms; let it go before the next
    // test installs its own answers.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    hui::testing::HttpStub::instance().clear();
}

std::string temp_root()
{
    char directory[] = "/tmp/hui-lounge-XXXXXX";
    if (mkdtemp(directory) == nullptr)
        return {};
    return directory;
}

} // namespace

TEST(Lounge, ACodeRefusedForASavedScreenIdAsksForANewId)
{
    const std::string root = temp_root();
    ASSERT_FALSE(root.empty());
    ASSERT_EQ(hui::save::write_atomic(root + "/lounge.txt", "old-screen\tdevice-1\n"), "");
    auto service = std::make_shared<CastService>();
    service->refused_id = "old-screen";
    answer_as(service);

    yt::Lounge lounge(root, "Test");
    lounge.start();
    const yt::Lounge::Status status = settled(lounge);
    finish(lounge);

    EXPECT_EQ(status.code, "123 456 789 012");
    EXPECT_TRUE(status.error.empty());
    EXPECT_EQ(service->new_ids.load(), 1);
    EXPECT_EQ(service->code_asks.load(), 2);
    std::string saved;
    ASSERT_TRUE(hui::save::read_file(root + "/lounge.txt", &saved));
    EXPECT_EQ(saved, "fresh-screen\tdevice-1\n"); // the device id is kept
    unlink((root + "/lounge.txt").c_str());
    rmdir(root.c_str());
}

TEST(Lounge, ACodeRefusedForANewScreenIdIsNotRetried)
{
    const std::string root = temp_root();
    ASSERT_FALSE(root.empty());
    auto service = std::make_shared<CastService>();
    service->refused_id = "fresh-screen";
    answer_as(service);

    yt::Lounge lounge(root, "Test");
    lounge.start();
    const yt::Lounge::Status status = settled(lounge);
    finish(lounge);

    EXPECT_TRUE(status.code.empty());
    EXPECT_EQ(status.error, "No TV code (HTTP 403)");
    EXPECT_EQ(service->new_ids.load(), 1);
    EXPECT_EQ(service->code_asks.load(), 1);
    unlink((root + "/lounge.txt").c_str());
    rmdir(root.c_str());
}

TEST(Lounge, AWorkingSavedScreenIdIsKept)
{
    const std::string root = temp_root();
    ASSERT_FALSE(root.empty());
    ASSERT_EQ(hui::save::write_atomic(root + "/lounge.txt", "old-screen\tdevice-1\n"), "");
    auto service = std::make_shared<CastService>();
    service->refused_id = "nobody";
    answer_as(service);

    yt::Lounge lounge(root, "Test");
    lounge.start();
    const yt::Lounge::Status status = settled(lounge);
    finish(lounge);

    EXPECT_EQ(status.code, "123 456 789 012");
    EXPECT_EQ(service->new_ids.load(), 0);
    std::string saved;
    ASSERT_TRUE(hui::save::read_file(root + "/lounge.txt", &saved));
    EXPECT_EQ(saved, "old-screen\tdevice-1\n");
    unlink((root + "/lounge.txt").c_str());
    rmdir(root.c_str());
}
