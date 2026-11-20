#pragma once
#include <cassert>
#include <string>
#include <utility>
#include <variant>

namespace maya {

struct Error {
    int code;
    std::string message;
};

template <class T> class Result {
  public:
    Result(T v) : v_(std::in_place_index<0>, std::move(v)) {}
    Result(Error e) : v_(std::in_place_index<1>, std::move(e)) {}

    bool ok() const noexcept { return v_.index() == 0; }
    explicit operator bool() const noexcept { return ok(); }

    T &value() & {
        assert(ok());
        return std::get<0>(v_);
    }
    const T &value() const & {
        assert(ok());
        return std::get<0>(v_);
    }
    T &&value() && {
        assert(ok());
        return std::get<0>(std::move(v_));
    }
    const Error &error() const {
        assert(!ok());
        return std::get<1>(v_);
    }

  private:
    std::variant<T, Error> v_;
};

template <> class Result<void> {
  public:
    Result() = default;
    Result(Error e) : err_(std::move(e)), ok_(false) {}

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error &error() const {
        assert(!ok_);
        return err_;
    }

  private:
    Error err_{};
    bool ok_ = true;
};

template <class T> [[nodiscard]] Result<std::decay_t<T>> Ok(T &&v) {
    return Result<std::decay_t<T>>(std::forward<T>(v));
}
[[nodiscard]] inline Result<void> Ok() { return Result<void>(); }

// Converts implicitly to Error, hence to any Result<T>.
[[nodiscard]] inline Error Err(int code, std::string msg) { return Error{code, std::move(msg)}; }

} // namespace maya
