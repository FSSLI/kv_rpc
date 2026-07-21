// bench/bench_kv_client.cc
// KV 服务网络压测客户端:多线程打 kv_server,统计 QPS 与 p50/p99 延迟。
// 纯客户端工具——不依赖 KV 引擎代码,只走 RPC 链路(RpcSyncClient + 内层 kvrpc proto),
// 因此测量的是「网络 + 序列化 + 引擎」的端到端延迟,正好和引擎本地 bench 对比开销占比。
//
// 用法:
//   bench_kv_client [host] [port] [threads] [duration_sec] [keys] [value_size] [read_percent]
// 默认: 127.0.0.1 9001 8 10 10000 128 90
//
// 两阶段:
//   load — 单线程顺序灌入 keys 个 key,报写入吞吐;
//   run  — threads 个线程混合读写(read_percent% Get,其余 Put),持续 duration_sec。
// 每个线程持有独立连接(RpcSyncClient 非线程安全),逐次操作计时,
// 按 op 类型分别统计 avg / p50 / p99 / p999。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "client/rpc_sync_client.h"
#include "kv_service.pb.h"

using namespace rpc;
using Clock = std::chrono::steady_clock;

namespace {

struct OpStats {
    std::vector<uint32_t> lat_us;  // 每次操作延迟(微秒)
    uint64_t errors = 0;           // 框架层失败 / 异常 / 业务非预期(如 Get 到 NOT_FOUND)
};

struct ThreadResult {
    OpStats get;
    OpStats put;
};

// 组内层请求 → 塞进 RpcRequest.payload(双层 proto),调 KVService.<method>,
// 解析内层响应。框架层失败 / parse 失败抛异常,由调用方计 error。
template <typename RespT>
kvrpc::StatusCode callKv(RpcSyncClient& client, const char* method,
                         const google::protobuf::Message& innerReq, RespT* innerResp) {
    RpcRequest req;
    req.set_payload(innerReq.SerializeAsString());
    RpcResponse resp = client.call("KVService", method, req, 5000);
    if (!resp.success()) {
        throw std::runtime_error("rpc failed: " + resp.error_msg());
    }
    if (!innerResp->ParseFromString(resp.payload())) {
        throw std::runtime_error("parse inner response failed");
    }
    return innerResp->status();
}

std::string makeKey(uint64_t i) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "user%010llu", static_cast<unsigned long long>(i));
    return buf;
}

// value 前几个字节嵌入序号(便于排查),其余填充 'x';无压缩场景下内容不影响结果。
std::string makeValue(uint64_t i, size_t size) {
    std::string v(size, 'x');
    int n = std::snprintf(&v[0], size, "%016llx", static_cast<unsigned long long>(i));
    (void)n;
    return v;
}

uint64_t percentile(const std::vector<uint32_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    size_t idx = static_cast<size_t>(p * sorted.size());
    if (idx >= sorted.size()) idx = sorted.size() - 1;
    return sorted[idx];
}

void printStats(const char* name, OpStats& st, double elapsed_sec) {
    std::sort(st.lat_us.begin(), st.lat_us.end());
    const uint64_t n = st.lat_us.size();
    const uint64_t sum = std::accumulate(st.lat_us.begin(), st.lat_us.end(), uint64_t{0});
    std::printf("  %-4s : %8llu ops | %8.0f ops/s | avg %6llu us | p50 %6llu us | p99 %6llu us | p999 %6llu us | err %llu\n",
                name,
                static_cast<unsigned long long>(n),
                elapsed_sec > 0 ? n / elapsed_sec : 0.0,
                static_cast<unsigned long long>(n ? sum / n : 0),
                static_cast<unsigned long long>(percentile(st.lat_us, 0.50)),
                static_cast<unsigned long long>(percentile(st.lat_us, 0.99)),
                static_cast<unsigned long long>(percentile(st.lat_us, 0.999)),
                static_cast<unsigned long long>(st.errors));
}

void worker(const std::string& host, uint16_t port,
            uint64_t keys, size_t valueSize, int readPercent,
            Clock::time_point deadline, unsigned seed,
            ThreadResult* out) {
    RpcSyncClient client(host, port);
    if (!client.connect()) {
        std::fprintf(stderr, "[worker] connect %s:%u failed\n", host.c_str(), port);
        out->get.errors += 1;
        return;
    }
    const std::string value = makeValue(seed, valueSize);
    while (Clock::now() < deadline) {
        const uint64_t k = rand_r(&seed) % keys;
        const bool isRead = (rand_r(&seed) % 100) < readPercent;
        const auto t0 = Clock::now();
        try {
            if (isRead) {
                kvrpc::GetRequest req;
                req.set_key(makeKey(k));
                kvrpc::GetResponse resp;
                const kvrpc::StatusCode st = callKv(client, "Get", req, &resp);
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
                if (st == kvrpc::OK) {
                    out->get.lat_us.push_back(static_cast<uint32_t>(us));
                } else {
                    out->get.errors += 1;  // key 已全部预灌,NOT_FOUND 说明服务端数据异常
                }
            } else {
                kvrpc::PutRequest req;
                req.set_key(makeKey(k));
                req.set_value(value);
                kvrpc::PutResponse resp;
                const kvrpc::StatusCode st = callKv(client, "Put", req, &resp);
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
                if (st == kvrpc::OK) {
                    out->put.lat_us.push_back(static_cast<uint32_t>(us));
                } else {
                    out->put.errors += 1;
                }
            }
        } catch (const std::exception& e) {
            (isRead ? out->get : out->put).errors += 1;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string host      = (argc > 1) ? argv[1] : "127.0.0.1";
    const uint16_t port         = (argc > 2) ? static_cast<uint16_t>(std::atoi(argv[2])) : 9001;
    const int threads           = (argc > 3) ? std::atoi(argv[3]) : 8;
    const int durationSec       = (argc > 4) ? std::atoi(argv[4]) : 10;
    const uint64_t keys         = (argc > 5) ? std::strtoull(argv[5], nullptr, 10) : 10000;
    const size_t valueSize      = (argc > 6) ? static_cast<size_t>(std::atoi(argv[6])) : 128;
    const int readPercent       = (argc > 7) ? std::atoi(argv[7]) : 90;

    std::printf("=== kv_rpc benchmark ===\n");
    std::printf("server %s:%u | threads %d | duration %ds | keys %llu | value %zuB | read:write = %d:%d\n",
                host.c_str(), port, threads, durationSec,
                static_cast<unsigned long long>(keys), valueSize, readPercent, 100 - readPercent);

    // ---- load 阶段:单线程灌 key ----
    {
        RpcSyncClient client(host, port);
        if (!client.connect()) {
            std::fprintf(stderr, "connect %s:%u failed — kv_server 起了吗?\n", host.c_str(), port);
            return 1;
        }
        const auto t0 = Clock::now();
        const std::string value = makeValue(0, valueSize);
        for (uint64_t i = 0; i < keys; ++i) {
            kvrpc::PutRequest req;
            req.set_key(makeKey(i));
            req.set_value(value);
            kvrpc::PutResponse resp;
            try {
                if (callKv(client, "Put", req, &resp) != kvrpc::OK) {
                    std::fprintf(stderr, "load put key %llu failed: %s\n",
                                 static_cast<unsigned long long>(i), resp.error_msg().c_str());
                    return 1;
                }
            } catch (const std::exception& e) {
                std::fprintf(stderr, "load failed at key %llu: %s\n",
                             static_cast<unsigned long long>(i), e.what());
                return 1;
            }
        }
        const double sec = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count() / 1e6;
        std::printf("[load] %llu puts in %.2fs -> %.0f ops/s\n",
                    static_cast<unsigned long long>(keys), sec, keys / sec);
    }

    // ---- run 阶段:多线程混合读写 ----
    std::vector<std::thread> pool;
    std::vector<ThreadResult> results(static_cast<size_t>(threads));
    const auto begin = Clock::now();
    const auto deadline = begin + std::chrono::seconds(durationSec);
    for (int i = 0; i < threads; ++i) {
        pool.emplace_back(worker, host, port, keys, valueSize, readPercent,
                          deadline, static_cast<unsigned>(i * 2654435761u + 1), &results[static_cast<size_t>(i)]);
    }
    for (auto& t : pool) t.join();
    const double elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count() / 1e6;

    // 合并各线程数据
    OpStats getAll, putAll;
    uint64_t getN = 0, putN = 0;
    for (auto& r : results) {
        getN += r.get.lat_us.size();
        putN += r.put.lat_us.size();
        getAll.errors += r.get.errors;
        putAll.errors += r.put.errors;
    }
    getAll.lat_us.reserve(getN);
    putAll.lat_us.reserve(putN);
    for (auto& r : results) {
        getAll.lat_us.insert(getAll.lat_us.end(), r.get.lat_us.begin(), r.get.lat_us.end());
        putAll.lat_us.insert(putAll.lat_us.end(), r.put.lat_us.begin(), r.put.lat_us.end());
    }

    std::printf("[run] %.2fs\n", elapsed);
    printStats("Get", getAll, elapsed);
    printStats("Put", putAll, elapsed);

    const uint64_t totalN = getN + putN;
    const uint64_t totalErr = getAll.errors + putAll.errors;
    std::printf("[overall] %llu ops | %.0f ops/s | errors %llu (%.2f%%)\n",
                static_cast<unsigned long long>(totalN),
                elapsed > 0 ? totalN / elapsed : 0.0,
                static_cast<unsigned long long>(totalErr),
                totalN + totalErr ? 100.0 * totalErr / (totalN + totalErr) : 0.0);
    // 机器可读一行流,方便直接贴 README:
    std::printf("[summary] get_qps=%.0f get_p50=%lluus get_p99=%lluus put_qps=%.0f put_p50=%lluus put_p99=%lluus total_qps=%.0f\n",
                getN / elapsed,
                static_cast<unsigned long long>([&]{ std::sort(getAll.lat_us.begin(), getAll.lat_us.end()); return percentile(getAll.lat_us, 0.50); }()),
                static_cast<unsigned long long>(percentile(getAll.lat_us, 0.99)),
                putN / elapsed,
                static_cast<unsigned long long>([&]{ std::sort(putAll.lat_us.begin(), putAll.lat_us.end()); return percentile(putAll.lat_us, 0.50); }()),
                static_cast<unsigned long long>(percentile(putAll.lat_us, 0.99)),
                totalN / elapsed);
    return totalErr == 0 ? 0 : 2;
}
