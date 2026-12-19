#pragma once

#include "ark/core/activation.hpp"

#include <any>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace ark::runtime {

enum class RequestPhase : uint8_t {
    Preparing, Committed, AwaitingConfirmation, Succeeded, Failed, Cancelled, TimedOut, Unconfirmed
};
enum class RequestCancel : uint8_t { Cancelled, TooLate, Finished, Denied };

struct RequestReceipt {
    uint64_t id;
    uint64_t owner_generation;
    RequestPhase phase;
    std::string error;
    std::any result;
    bool retryable;
};

struct RequestRecord;
struct RequestBook;

// Internal capability. Only the admitting service can move the commit point.
// Consumers recovering a handle by number go through dispatcher.find_request().
class AsyncRequest {
public:
    using Listener = std::function<void(const RequestReceipt&)>;
    AsyncRequest() = default;
    explicit operator bool() const noexcept { return bool(record_); }
    uint64_t id() const noexcept;
    core::OwnerToken owner() const noexcept;
    RequestPhase phase() const noexcept;
    bool terminal() const noexcept;
    bool live() const noexcept;
    bool commit() const;
    bool await_confirmation() const;
    RequestCancel cancel() const;
    // finish records a known outcome now. complete queues a worker proposal
    // for adjudication on Main/GL. Neither calls a listener inline.
    bool finish(RequestPhase phase, std::string error = {}, std::any result = {}, bool retryable = false) const;
    bool complete(RequestPhase phase, std::string error = {}, std::any result = {}, bool retryable = false) const;
    std::shared_ptr<const RequestReceipt> receipt() const;
    uint64_t subscribe(Listener fn) const;
    bool unsubscribe(uint64_t subscription) const;
    bool progress(std::function<void()> fn) const;
    // Release detaches observers. Retirement also stops uncommitted work.
    bool release() const { return detach(false); }
    bool retire() const { return detach(true); }
    bool released() const;

private:
    friend class MainThreadDispatcher;
    friend struct RequestBook;
    explicit AsyncRequest(std::shared_ptr<RequestRecord> record) : record_(std::move(record)) {}
    bool detach(bool retiring) const;
    bool resolve(bool defer, RequestPhase phase, std::string error, std::any result, bool retryable) const;
    std::shared_ptr<RequestRecord> record_;
};

} // namespace ark::runtime
