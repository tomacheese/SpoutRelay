#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

extern "C" {
#include <libavcodec/codec_id.h>
}

#include "rtsp/rtsp_publisher_client.hpp"
#include "test_utils.hpp"

namespace {

bool recv_request(SOCKET s, std::string& method, std::string& cseq,
                  std::string& transport) {
    std::string buf;
    char c;
    while (buf.size() < 4 || buf.compare(buf.size() - 4, 4, "\r\n\r\n") != 0) {
        if (recv(s, &c, 1, 0) != 1) return false;
        buf.push_back(c);
    }

    method = buf.substr(0, buf.find(' '));

    auto header = [&buf](const std::string& name) {
        const size_t pos = buf.find("\r\n" + name + ":");
        if (pos == std::string::npos) return std::string();
        const size_t start = pos + 2 + name.size() + 1;
        const size_t end   = buf.find("\r\n", start);
        const std::string v = buf.substr(start, end - start);
        const size_t first  = v.find_first_not_of(' ');
        return first == std::string::npos ? std::string() : v.substr(first);
    };

    cseq      = header("CSeq");
    transport = header("Transport");

    const std::string len = header("Content-Length");
    int remaining = len.empty() ? 0 : std::stoi(len);
    while (remaining > 0) {
        if (recv(s, &c, 1, 0) != 1) return false;
        --remaining;
    }
    return true;
}

// Serves `connections` RTSP publish sessions one after another. After each
// RECORD reply the connection is reset so the client's next writes fail.
void run_fake_rtsp_server(SOCKET listener, int connections) {
    for (int i = 0; i < connections; ++i) {
        SOCKET s = accept(listener, nullptr, nullptr);
        if (s == INVALID_SOCKET) return;

        DWORD timeout_ms = 5000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

        std::string method, cseq, transport;
        while (recv_request(s, method, cseq, transport)) {
            std::string reply = "RTSP/1.0 200 OK\r\nCSeq: " + cseq + "\r\n";
            if (method == "SETUP") {
                reply += "Session: 1\r\nTransport: " + transport + "\r\n";
            }
            reply += "\r\n";
            send(s, reply.c_str(), static_cast<int>(reply.size()), 0);
            if (method == "RECORD") break;
        }

        // Let the client read the RECORD reply before the abortive close discards it.
        Sleep(50);
        linger lg{1, 0};
        setsockopt(s, SOL_SOCKET, SO_LINGER,
                   reinterpret_cast<const char*>(&lg), sizeof(lg));
        closesocket(s);
    }
}

DWORD process_handle_count() {
    DWORD count = 0;
    VERIFY(GetProcessHandleCount(GetCurrentProcess(), &count));
    return count;
}

// One connect -> send until failure -> disconnect cycle against the fake server.
void run_failed_send_cycle(int port) {
    RtspConfig cfg;
    cfg.url             = "rtsp://127.0.0.1:" + std::to_string(port) + "/live";
    cfg.connect_timeout_ms = 5000;
    cfg.send_timeout_ms    = 500;

    EncoderController::CodecInfo codec;
    codec.codec_id = AV_CODEC_ID_H264;
    codec.width    = 640;
    codec.height   = 360;
    codec.fps      = 30;

    RtspPublisherClient client;
    std::string error;
    VERIFY_MSG(client.connect(cfg, codec, error), error.c_str());
    VERIFY(client.is_connected());

    EncodedPacket pkt;
    pkt.data.assign(4096, 0x55);
    pkt.data[0] = 0; pkt.data[1] = 0; pkt.data[2] = 0; pkt.data[3] = 1;
    pkt.data[4] = 0x65;
    pkt.is_key_frame = true;

    bool failed = false;
    for (int i = 0; i < 100 && !failed; ++i) {
        pkt.pts = pkt.dts = i;
        pkt.duration = 1;
        failed = !client.send_packet(pkt);
        if (!failed) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    VERIFY_MSG(failed, "send_packet never failed after the server reset the connection");
    VERIFY(!client.is_connected());

    client.disconnect();
    VERIFY(!client.is_connected());
    client.disconnect();
    VERIFY(!client.is_connected());
}

}  // namespace

int run_rtsp_publisher_client_tests() {
    WSADATA wsa;
    VERIFY(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    constexpr int kCycles = 20;

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    VERIFY(listener != INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    addr.sin_port = 0;
    VERIFY(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    VERIFY(listen(listener, 4) == 0);
    int addr_len = sizeof(addr);
    VERIFY(getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0);
    const int port = ntohs(addr.sin_port);

    // +1 warm-up cycle so one-time FFmpeg initialization is not counted.
    std::thread server(run_fake_rtsp_server, listener, kCycles + 1);

    run_failed_send_cycle(port);
    const DWORD before = process_handle_count();
    for (int i = 0; i < kCycles; ++i) run_failed_send_cycle(port);
    const DWORD after = process_handle_count();

    server.join();
    closesocket(listener);
    WSACleanup();

    // Each leaked cycle keeps its RTSP socket open, so a leak grows the count by
    // at least kCycles; the threshold of kCycles / 2 leaves room for unrelated handle churn.
    VERIFY_MSG(after < before + kCycles / 2,
               "process handle count grew across failed-send cycles (socket leak)");
    std::printf("[PASS] rtsp client releases its socket after a send failure "
                "(handles %lu -> %lu over %d cycles)\n",
                static_cast<unsigned long>(before),
                static_cast<unsigned long>(after), kCycles);
    return 0;
}
