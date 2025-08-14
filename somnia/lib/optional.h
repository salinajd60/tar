#pragma once

#include "common_basic.h"
#include <optional>
#include <ostream>
#include <type_traits>

// This file defines an Optional type that wraps std::optional and provides some extra
// functionality:
//
// * Support for optional reference types. These behave very similarly to pointers, but provide a
// clearer API by being explicit when a value can be missing.
//
// * Added a number of useful monadic functions.
//
// One of the reasons that std::optional does not support reference types is because of the debate /
// holy war about rebind vs assign-through semantics. In C++, when you assign a value to a reference
// variable, the original variable that the reference refers to gets assigned to the new value
// (assign-through). However, it is difficult for std::optional to be consistent with references in
// this way, because what happens if you try and assign to an empty reference optional? What does it
// assign-through to?
//
// As a result of this drawback, we chose to expose rebind semantics instead. This means: if you
// assign an lvalue to an reference optional, it will then refer to the lvalue it was assigned to
// (behaving more like a pointer).

namespace somnia {
template <typename T>
class Optional;

// The `optional_type` type trait is useful to both determine whether T is an Optional, and to
// extract what the inner type is.
template <typename T>
struct optional_type {
  constexpr static bool value = false;
};
template <typename T>
struct optional_type<Optional<T>> {
  using type = T;
  constexpr static bool value = true;
};
template <typename T>
using optional_type_t = typename optional_type<T>::type;
template <typename T>
inline constexpr auto is_optional_type_v = optional_type<T>::value;

namespace optional_detail {
// Here, we define a type called OptionalBase, which is partially specialised for reference types
// (to support optional references). The only purpose of OptionalBase is to define the base
// functionality, such as storing a value, construction, and checking whether a value exists. This
// is useful, because it allows us to write monadic functions (map, flat_map, etc) without having to
// duplicate them in the partial specialization.
//
// We later define an Optional type that inherits from OptionalBase<T>, pulls in the relevant
// constructors, and delegates where necessary.
template <typename T>
class OptionalBase {
public:
  constexpr OptionalBase() = default;
  constexpr OptionalBase(const OptionalBase&) = default;
  constexpr OptionalBase(OptionalBase&&) noexcept(
      std::is_nothrow_move_constructible_v<std::optional<T>>) = default;
  constexpr OptionalBase(std::nullopt_t) noexcept {};
  // Convert from a type, which may be different to T. Enabled only if U is not an optional type.
  template <typename U,
            typename = std::enable_if_t<
                std::conjunction_v<std::negation<std::is_base_of<OptionalBase, std::decay_t<U>>>,
                                   std::is_constructible<T, U>>>>
  constexpr OptionalBase(U&& value) : storage_{std::forward<U>(value)} {}
  // Convert from an optional of a different type to T. Enabled only if T is constructible from U,
  // but not equal to U.
  template <typename U,
            typename = std::enable_if_t<!std::is_same_v<U, T> && std::is_constructible_v<T, U>>>
  constexpr explicit OptionalBase(const OptionalBase<U>& opt)
  : storage_{opt ? std::optional<T>{*opt} : std::nullopt} {}
  // Convert from an optional of a different type to T. Enabled only if T is constructible from U,
  // but not equal to U.
  template <typename U,
            typename = std::enable_if_t<!std::is_same_v<U, T> && std::is_constructible_v<T, U>>>
  constexpr explicit OptionalBase(OptionalBase<U>&& opt)
  : storage_{opt ? std::optional<T>{std::move(*opt)} : std::nullopt} {}
  // In-place constructor
  template <typename... Args>
  constexpr explicit OptionalBase(std::in_place_t, Args&&... args)
  : storage_{std::in_place, std::forward<Args>(args)...} {}

  OptionalBase& operator=(const OptionalBase&) = default;
  OptionalBase&
  operator=(OptionalBase&&) noexcept(std::is_nothrow_move_assignable_v<std::optional<T>>) = default;

  // Modifiers.
  void reset() noexcept {
    storage_.reset();
  }
  template <typename... Args>
  T& emplace(Args&&... args) {
    return storage_.emplace(std::forward<Args>(args)...);
  }

  // Observers.
  constexpr const T* operator->() const {
    DEBUG_ASSERT(storage_);
    return storage_.operator->();
  }
  constexpr T* operator->() {
    DEBUG_ASSERT(storage_);
    return storage_.operator->();
  }
  constexpr const T& operator*() const& {
    DEBUG_ASSERT(storage_);
    return *storage_;
  }
  constexpr T& operator*() & {
    DEBUG_ASSERT(storage_);
    return *storage_;
  }
  constexpr T&& operator*() && {
    DEBUG_ASSERT(storage_);
    return *std::move(storage_);
  }
  constexpr explicit operator bool() const noexcept {
    return storage_.has_value();
  }
  constexpr bool has_value() const noexcept {
    return storage_.has_value();
  }
  constexpr T& value() & {
    return storage_.value();
  }
  constexpr T& value_checked() & {
    RELEASE_ASSERT(storage_);
    return storage_.value();
  }
  constexpr const T& value() const& {
    return storage_.value();
  }
  constexpr const T& value_checked() const& {
    RELEASE_ASSERT(storage_);
    return storage_.value();
  }
  constexpr T&& value() && {
    return std::move(storage_).value();
  }
  template <class U>
  constexpr T value_or(U&& default_value) const& {
    return storage_.value_or(std::forward<U>(default_value));
  }
  template <class U>
  constexpr T value_or(U&& default_value) && {
    return std::move(storage_).value_or(std::forward<U>(default_value));
  }

protected:
  // Assignment operators.
  void assign(std::nullopt_t) noexcept {
    storage_ = std::nullopt;
  }
  // Convert from a type, which may be different to T. Forwards to the internal optional type.
  template <typename U>
  void assign(U&& value) noexcept {
    storage_ = std::forward<U>(value);
  }

private:
  std::optional<T> storage_;
};

template <typename T>
class OptionalBase<T&> {
public:
  constexpr OptionalBase() = default;
  constexpr OptionalBase(const OptionalBase& opt) = default;
  constexpr OptionalBase(OptionalBase&& opt) = default;
  constexpr OptionalBase(std::nullopt_t) noexcept {}
  // Convert from an lvalue reference type, which may be different to T.
  template <typename U, typename = std::enable_if_t<std::is_constructible_v<T*, U*>>>
  constexpr OptionalBase(U& value) : ptr_{&value} {}
  // Convert from an optional of a lvalue reference type, which may be different to T.
  template <typename U, typename = std::enable_if_t<std::is_constructible_v<T*, U*>>>
  constexpr OptionalBase(const OptionalBase<U&>& opt) noexcept : ptr_{opt.ptr} {}
  // Convert from an optional of a value type which T& can bind to.
  template <typename U,
            typename = std::enable_if<std::is_constructible_v<T*, U*> && !std::is_reference_v<U>>>
  constexpr OptionalBase(OptionalBase<U>& opt) : ptr_{opt ? &*opt : nullptr} {}
  // Convert from a const optional of a value type which T& can bind to. This function only
  // participates in overload resolution if T is const.
  template <typename U,
            typename = std::enable_if_t<std::is_const_v<T> && std::is_constructible_v<T*, U*> &&
                                        !std::is_reference_v<U>>>
  constexpr OptionalBase(const OptionalBase<U>& opt) : ptr_{opt ? &*opt : nullptr} {}

  OptionalBase& operator=(const OptionalBase&) = default;
  OptionalBase& operator=(OptionalBase&&) noexcept = default;

  // Modifiers.
  void reset() noexcept {
    ptr_ = nullptr;
  }
  void emplace(T& reference) noexcept {
    ptr_ = &reference;
  }

  // Observers.
  constexpr T* operator->() const {
    DEBUG_ASSERT(ptr_ != nullptr);
    return ptr_;
  }
  constexpr T& operator*() const {
    DEBUG_ASSERT(ptr_ != nullptr);
    return *ptr_;
  }
  constexpr explicit operator bool() const noexcept {
    return ptr_ != nullptr;
  }
  constexpr bool has_value() const noexcept {
    return ptr_ != nullptr;
  }
  constexpr T& value() const {
    DEBUG_ASSERT(ptr_ != nullptr);
    return *ptr_;
  }
  constexpr T& value_checked() const {
    RELEASE_ASSERT(ptr_ != nullptr);
    return *ptr_;
  }
  constexpr T& value_or(T& default_value) {
    return ptr_ ? *ptr_ : default_value;
  }

protected:
  // Assignment operators.
  void assign(std::nullopt_t) noexcept {
    ptr_ = nullptr;
  }
  // Convert from an lvalue reference type, which may be different to T.
  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U&, T&>>>
  void assign(U& value) noexcept {
    ptr_ = &value;
  }
  // Convert from an optional of a lvalue reference type, which may be different to T.
  template <typename U>
  void assign(const OptionalBase<U&> opt) noexcept {
    ptr_ = opt ? &*opt : nullptr;
  }

private:
  T* ptr_ = nullptr;

  // This is required so that all instantiations of OptionalBase can access internals of other
  // OptionalBase instantiations, such as the OptionalBase(const OptionalBase<U&>& opt) above.
  template <typename U>
  friend class OptionalBase;
};
}  // namespace optional_detail

// The real optional type.
//
// Note that inheritance is used here to avoid duplicating the monadic utility functions in both
// specialisations of OptionalBase. If the monadic functions didn't exist, we could consider
// removing the inheritance, and partially specialising Optional<T> instead.
template <typename T>
class Optional : public optional_detail::OptionalBase<T> {
public:
  using value_type = T;

  using optional_detail::OptionalBase<T>::OptionalBase;
  using optional_detail::OptionalBase<T>::reset;
  using optional_detail::OptionalBase<T>::emplace;
  using optional_detail::OptionalBase<T>::operator->;
  using optional_detail::OptionalBase<T>::operator*;
  using optional_detail::OptionalBase<T>::operator bool;
  using optional_detail::OptionalBase<T>::has_value;
  using optional_detail::OptionalBase<T>::value;
  using optional_detail::OptionalBase<T>::value_checked;
  using optional_detail::OptionalBase<T>::value_or;

  Optional(const Optional& other) = default;
  Optional(Optional&& other) = default;

  Optional& operator=(const Optional& other) = default;
  Optional& operator=(Optional&& other) = default;

  // In the case that we have an Optional&, this template will be preferred over any of the default
  // assignment operators due to refernce collapsing. In that case, we should disable this template
  // if U is an Optional.
  template <typename U,
            typename = std::enable_if_t<
                !std::is_same_v<std::remove_cv_t<std::remove_reference_t<U>>, Optional>>>
  Optional& operator=(U&& rhs) {
    optional_detail::OptionalBase<T>::assign(std::forward<U>(rhs));
    return *this;
  }

  // Takes a functor mapping T to U, and converts Optional<T> into Optional<U> by calling the
  // functor if the value is set.
  template <typename F>
  Optional<std::invoke_result_t<F&&, T&>> map(F&& function) & {
    if (has_value()) {
      return {std::forward<F>(function)(value())};
    } else {
      return std::nullopt;
    }
  }
  template <typename F>
  Optional<std::invoke_result_t<F&&, const T&>> map(F&& function) const& {
    if (has_value()) {
      return {std::forward<F>(function)(value())};
    } else {
      return std::nullopt;
    }
  }
  template <typename F>
  auto
  map(F&& function) && -> Optional<std::invoke_result_t<F&&, decltype(std::move(*this).value())>> {
    if (has_value()) {
      return {std::forward<F>(function)(std::move(*this).value())};
    } else {
      return std::nullopt;
    }
  }

  // Takes a functor mapping T to Optional<U>, and converts Optional<T> into Optional<U> by calling
  // the functor if the value is set.
  template <typename F>
  Optional<optional_type_t<std::invoke_result_t<F&&, T&>>> flat_map(F&& function) & {
    if (has_value()) {
      return std::forward<F>(function)(value());
    } else {
      return std::nullopt;
    }
  }
  template <typename F>
  Optional<optional_type_t<std::invoke_result_t<F&&, const T&>>> flat_map(F&& function) const& {
    if (has_value()) {
      return std::forward<F>(function)(value());
    } else {
      return std::nullopt;
    }
  }
  template <typename F>
  auto flat_map(F&& function) && -> Optional<
      optional_type_t<std::invoke_result_t<F&&, decltype(std::move(*this).value())>>> {
    if (has_value()) {
      return std::forward<F>(function)(std::move(*this).value());
    } else {
      return std::nullopt;
    }
  }

  // Takes a functor operating on T, and calls it if this Optional has a value.
  template <typename F>
  std::enable_if_t<std::is_invocable_v<F&&, T&>, bool> if_present(F&& function) & {
    if (has_value()) {
      std::forward<F>(function)(value());
      return true;
    }
    return false;
  }
  template <typename F>
  std::enable_if_t<std::is_invocable_v<F&&, const T&>, bool> if_present(F&& function) const& {
    if (has_value()) {
      std::forward<F>(function)(value());
      return true;
    }
    return false;
  }
  template <typename F>
  auto if_present(F&& function) && -> std::enable_if_t<
      std::is_invocable_v<F&&, decltype(std::move(*this).value())>, bool> {
    if (has_value()) {
      std::forward<F>(function)(std::move(*this).value());
      return true;
    }
    return false;
  }

  // Takes a functor that returns a T, and calls it if this Optional has no value.
  template <typename F>
  T or_else(F&& function) const& {
    static_assert(std::is_invocable_r_v<T, F&&>);
    if (has_value()) {
      return value();
    } else {
      return std::forward<F>(function)();
    }
  }

  template <typename F>
  T or_else(F&& function) && {
    static_assert(std::is_invocable_r_v<T, F&&>);
    if (has_value()) {
      return std::move(*this).value();
    } else {
      return std::forward<F>(function)();
    }
  }

  Optional<T&> as_ref() {
    return *this;
  }

  Optional<const T&> as_ref() const {
    return *this;
  }

  Optional<const T&> as_cref() {
    return *this;
  }

  template <typename U>
  Optional<U> map_to() {
    if (*this) {
      return Optional<U>(**this);
    } else {
      return std::nullopt;
    }
  }
};

// This enables us to write "Optional{x}" rather than "Optional<int>{x}" (if x is an int).
template <typename T>
Optional(T) -> Optional<T>;

// Comparison operators between std::nullopt_t.
template <typename T>
constexpr bool operator==(const Optional<T>& lhs, std::nullopt_t) {
  return !lhs;
}

template <typename T>
constexpr bool operator==(std::nullopt_t, const Optional<T>& rhs) {
  return !rhs;
}

template <typename T>
constexpr bool operator!=(const Optional<T>& lhs, std::nullopt_t) {
  return static_cast<bool>(lhs);
}

template <typename T>
constexpr bool operator!=(std::nullopt_t, const Optional<T>& rhs) {
  return static_cast<bool>(rhs);
}

// Comparison operators between Optionals.
template <typename T, typename U>
constexpr bool operator==(const Optional<T>& lhs, const Optional<U>& rhs) {
  return static_cast<bool>(lhs) == static_cast<bool>(rhs) && (!lhs || *lhs == *rhs);
}

template <typename T, typename U>
constexpr bool operator==(const Optional<T&>& lhs, const Optional<U&>& rhs) {
  return static_cast<bool>(lhs) == static_cast<bool>(rhs) && (!lhs || *lhs == *rhs);
}

template <typename T, typename U>
constexpr bool operator!=(const Optional<T>& lhs, const Optional<U>& rhs) {
  return static_cast<bool>(lhs) != static_cast<bool>(rhs) ||
      (static_cast<bool>(lhs) && *lhs != *rhs);
}

template <typename T, typename U>
constexpr bool operator!=(const Optional<T&>& lhs, const Optional<U&>& rhs) {
  return static_cast<bool>(lhs) != static_cast<bool>(rhs) ||
      (static_cast<bool>(lhs) && *lhs != *rhs);
}

// Creation.
template <typename T>
constexpr Optional<std::decay_t<T>> make_optional(T&& t) {
  return Optional<std::decay_t<T>>{std::forward<T>(t)};
}

template <typename T, typename... Args>
constexpr Optional<T> make_optional(Args&&... args) {
  return Optional<T>{std::in_place, std::forward<Args>(args)...};
}

template <typename T, typename U, typename... Args>
constexpr Optional<T> make_optional(std::initializer_list<U> il, Args&&... args) {
  return Optional<T>{std::in_place, il, std::forward<Args>(args)...};
}

// Stream operator.
template <typename T, typename = decltype(std::declval<std::ostream&>() << std::declval<T&>())>
inline std::ostream& operator<<(std::ostream& os, const Optional<T>& optional) {
  if (optional) {
    os << *optional;
  } else {
    os << "(none)";
  }
  return os;
}
}  // namespace somnia

namespace somnia {
template <typename T>
struct HeapOptional {
  using element_type = T;

  HeapOptional() : HeapOptional(std::nullopt) {}
  HeapOptional(Optional<T> optional)
  : value{optional ? std::make_unique<T>(std::forward<T>(*optional)) : nullptr} {}
  HeapOptional(std::nullopt_t) : HeapOptional(Optional<T>{}) {}

  HeapOptional(const HeapOptional& other)
  : HeapOptional(other ? Optional<T>{*other} : Optional<T>{std::nullopt}) {}

  HeapOptional& operator=(const HeapOptional& other) {
    if (other.value && value) {
      *value = *other.value;
    } else if (other.value && !value) {
      value = std::make_unique<T>(*other.value);
    } else {
      value.reset();
    }
    return *this;
  }

  HeapOptional(HeapOptional&&) = default;
  HeapOptional& operator=(HeapOptional&&) = default;

  HeapOptional& operator=(const Optional<T>& other) {
    *this = HeapOptional(other);
    return *this;
  }

  HeapOptional& operator=(Optional<T>&& other) {
    *this = HeapOptional(std::move(other));
    return *this;
  }

  T& operator*() {
    return *value;
  }

  const T& operator*() const {
    return *value;
  }

  T* operator->() {
    return value.get();
  }

  const T* operator->() const {
    return value.get();
  }

  operator bool() const {
    return value.operator bool();
  }

  bool has_value() const {
    return value.operator bool();
  }

  template <typename... Args>
  void emplace(Args&&... args) {
    if (value) {
      *value = T{std::forward<Args>(args)...};
    } else {
      value = std::make_unique<T>(std::forward<Args>(args)...);
    }
  }

  void reset() {
    value.reset();
  }

private:
  std::unique_ptr<T> value;
};

}  // namespace somnia