// src/kv_service.cc
//
// KVService 骨架:框架层(方法注册 / 内层 proto 解析 / 响应收尾)已写好,
// 3 个 TODO 留给你——每个 TODO 是"调 KVDB + 把 kv::Status 映射成 kvrpc::StatusCode",
// 逐行伪代码和面试考点都在注释里。
//
// 骨架行为:所有方法返回 IO_ERROR + "TODO not implemented",
// 所以 test_kv_rpc_e2e 在填完 TODO 前必然挂在 CASE 1,这是预期,不是 bug。

#include "kv_service.h"

#include "kv_service.pb.h"  // kvrpc::{Get,Put,Delete}{Request,Response}(构建时由 protoc 现场生成)
#include "kv_db.h"          // kv::KVDB / kv::Status

namespace rpc {

KVService::KVService(kv::KVDB* db) : db_(db) {
    registerMethod("Get",    [this](const RpcRequest& req, RpcResponse* resp) { this->get(req, resp); });
    registerMethod("Put",    [this](const RpcRequest& req, RpcResponse* resp) { this->put(req, resp); });
    registerMethod("Delete", [this](const RpcRequest& req, RpcResponse* resp) { this->del(req, resp); });
}

namespace {

// 通用收尾(已写好):业务响应序列化后塞进 RpcResponse.payload。
// 注意这里 success 恒为 true——能走到这说明"方法找到了、执行了",
// 框架层职责已尽;业务成败由内层 status 表达。
template <typename BizRespT>
void finish(RpcResponse* response, const BizRespT& bizResp) {
    response->set_success(true);
    response->set_payload(bizResp.SerializeAsString());
}

} // namespace

// ============================================================================
// Get
// ============================================================================
void KVService::get(const RpcRequest& request, RpcResponse* response) {
    // ---- 框架层(已写好):解析内层 GetRequest ----
    kvrpc::GetRequest getReq;
    if (!getReq.ParseFromString(request.payload())) {
        response->set_success(false);
        response->set_error_msg("KVService.Get: parse GetRequest failed");
        return;
    }

    kvrpc::GetResponse getResp;
    // ======================= TODO #1:调引擎查 key =======================
    // 目标:调 db_->Get,按结果填充 getResp 的 status / value / error_msg。
    //
    // 逐行伪代码:
    //   std::string value;
    //   kv::Status s = db_->Get(getReq.key(), &value);
    //   if (s.ok()) {
    //       getResp.set_status(kvrpc::OK);
    //       getResp.set_value(value);
    //   } else if (s.IsNotFound()) {
    //       getResp.set_status(kvrpc::NOT_FOUND);
    //       getResp.set_error_msg(s.ToString());
    //   } else {
    //       getResp.set_status(kvrpc::IO_ERROR);
    //       getResp.set_error_msg(s.ToString());
    //   }
    //
    // 面试考点:
    //  1. NotFound 为什么不走 response->set_success(false)?
    //     —— "key 不存在"是存储的正常语义(尤其 Delete 之后),不是调用失败。
    //        success=false 只留给 parse 失败、服务/方法不存在这类框架层问题。
    //        双层错误模型:传输层(success)× 业务层(status),正交。
    //  2. KVDB::Get 为什么不是 const?
    //     —— 读路径会改变内部状态:BlockCache 填入、TableCache 打开文件,
    //        还有布隆过滤器/缓存命中统计。"逻辑只读"≠"物理只读"。
    // ===================================================================
    // getResp.set_status(kvrpc::IO_ERROR);
    // getResp.set_error_msg("TODO #1 not implemented: call db_->Get and map status");
    std::string value;
    kv::Status s = db_->Get(getReq.key(), &value);
    if (s.ok()) {
        getResp.set_status(kvrpc::OK);
        getResp.set_value(value);
    } else if (s.IsNotFound()) {
        getResp.set_status(kvrpc::NOT_FOUND);
        getResp.set_error_msg(s.ToString());
    } else {
        getResp.set_status(kvrpc::IO_ERROR);
        getResp.set_error_msg(s.ToString());
    }
    finish(response, getResp);
}

// ============================================================================
// Put
// ============================================================================
void KVService::put(const RpcRequest& request, RpcResponse* response) {
    kvrpc::PutRequest putReq;
    if (!putReq.ParseFromString(request.payload())) {
        response->set_success(false);
        response->set_error_msg("KVService.Put: parse PutRequest failed");
        return;
    }

    kvrpc::PutResponse putResp;
    // ======================= TODO #2:调引擎写入 =======================
    // 目标:调 db_->Put,按结果填充 putResp。
    //
    // 逐行伪代码:
    //   kv::Status s = db_->Put(putReq.key(), putReq.value());
    //   if (s.ok()) {
    //       putResp.set_status(kvrpc::OK);
    //   } else {
    //       putResp.set_status(kvrpc::IO_ERROR);
    //       putResp.set_error_msg(s.ToString());
    //   }
    //
    // 面试考点:
    //  1. Put 是幂等的吗?——覆盖写语义,同 key 重复 Put 结果一致,
    //     幂等;这也让客户端超时后安全重试(不用去重)。
    //  2. Put 的延迟从哪来?——WAL 追加(当前每次 fsync)+ memtable 跳表插入;
    //     写满 write_buffer_size 触发切 imm_,可能等后台 flush(MakeRoomForWrite)。
    //     这些都是 Week 3 已经做过的内容,串起来讲就是完整写路径。
    // =================================================================
    // putResp.set_status(kvrpc::IO_ERROR);
    // putResp.set_error_msg("TODO #2 not implemented: call db_->Put and map status");
    kv::Status s = db_->Put(putReq.key(), putReq.value());
    if (s.ok()) {
        putResp.set_status(kvrpc::OK);
    } else {
        putResp.set_status(kvrpc::IO_ERROR);
        putResp.set_error_msg(s.ToString());
    }
    finish(response, putResp);
}

// ============================================================================
// Delete
// ============================================================================
void KVService::del(const RpcRequest& request, RpcResponse* response) {
    kvrpc::DeleteRequest delReq;
    if (!delReq.ParseFromString(request.payload())) {
        response->set_success(false);
        response->set_error_msg("KVService.Delete: parse DeleteRequest failed");
        return;
    }

    kvrpc::DeleteResponse delResp;
    // ======================= TODO #3:调引擎删除 =======================
    // 目标:调 db_->Delete,按结果填充 delResp。
    //
    // 逐行伪代码:
    //   kv::Status s = db_->Delete(delReq.key());
    //   if (s.ok()) {
    //       delResp.set_status(kvrpc::OK);
    //   } else {
    //       delResp.set_status(kvrpc::IO_ERROR);
    //       delResp.set_error_msg(s.ToString());
    //   }
    //
    // 面试考点:
    //  1. 删除一个不存在的 key 为什么也返回 OK?
    //     —— LSM 的 Delete 是写一条 tombstone(本质也是一次"写入"),
    //        引擎不检查 key 是否存在;存在性要在 Get 时才暴露(NOT_FOUND)。
    //        与 LevelDB 语义一致:tombstone 由 compaction 真正清掉。
    //  2. 为什么成员函数叫 del 而线上方法名叫 "Delete"?
    //     —— delete 是 C++ 关键字;RPC 方法名只是 registerMethod 的字符串,
    //        与 C++ 符号解耦。
    // =================================================================
    // delResp.set_status(kvrpc::IO_ERROR);
    // delResp.set_error_msg("TODO #3 not implemented: call db_->Delete and map status");
    kv::Status s = db_->Delete(delReq.key());
    if (s.ok()) {
        delResp.set_status(kvrpc::OK);
    } else {
        delResp.set_status(kvrpc::IO_ERROR);
        delResp.set_error_msg(s.ToString());
    }
    finish(response, delResp);
}

} // namespace rpc
