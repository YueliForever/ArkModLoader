#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <variant>

namespace ark::core {

enum class ErrorCode {
    IoError,
    UnsupportedSchema,
    CorruptCrc,
    InvalidArg,
    QueueFull,
    Unavailable,
    NotFound,
};

struct Error {
    ErrorCode code;
    std::string context;
};

template <class T, class E = Error>
class [[nodiscard]] Result {
public:
    static Result success(T value) {
        return Result(std::in_place_index<0>, std::move(value));
    }

    static Result failure(E error) {
        return Result(std::in_place_index<1>, std::move(error));
    }

    [[nodiscard]] bool ok() const noexcept { return storage_.index() == 0; }
    [[nodiscard]] const T& value() const & { return std::get<0>(storage_); }
    [[nodiscard]] T&& value() && { return std::get<0>(std::move(storage_)); }
    [[nodiscard]] const E& error() const & { return std::get<1>(storage_); }

private:
    template <std::size_t Index, class U>
    Result(std::in_place_index_t<Index> tag, U&& value)
        : storage_(tag, std::forward<U>(value)) {}

    std::variant<T, E> storage_;
};

} // namespace ark::core
