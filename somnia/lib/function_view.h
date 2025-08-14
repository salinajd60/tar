#pragma once

#include <memory>
#include <type_traits>

namespace somnia {

template <typename TSignature>
class FunctionView;

// FunctionView is a lightweight non-owning wrapper over a functor, that avoids the overhead of
// `std::function` when passing short-lived functors (such as lambdas) into other functions.
//
// It is mostly useful for passing callbacks to other functions, for example:
//
//  void ForEachObject(std::vector<int>& list, FunctionView<void(int)> callback) {
//    for (int object : list) {
//      callback(object);
//    }
//  }
//
// (I know range-based for makes this example not very useful, but it's only meant to show usage of
// FunctionView.)
//
// If we were to use a `std::function` here instead, there is an additional cost of constructing the
// `std::function` (as it is a heavy heap-allocating object that's designed to store and own any
// possible callable object), and calling it (if the compile can't inline the `std::function` invoke
// machinery). If we don't need to pay the cost of allocation and storage of callable objects, then
// `FunctionView` can increase performance significantly.
//
// Note that FunctionView DOES NOT COPY THE FUNCTOR OBJECT. That means that you MUST ensure that the
// lifetime of the functor object is >= the lifetime of the FunctionView. For example, this is fine:
//
//  ForEachObject(list, [](int) { /* do something */ });
//
// but this will definitely crash (because the lambda gets destroyed at the end of the first line):
//
//  FunctionView<void(int)> f = [](int) { /* do something */ };
//  ForEachObject(list, f);
//
// In cases where you need to store a lambda and extend its lifetime, use an std::function instead.
//
// More information and benchmarks can be found in this blog post:
//  https://vittorioromeo.info/index/blog/passing_functions_to_functions.html
//
// TL;DR: Treat FunctionView as a pointer to a (possibly temporary) callable object.
template <typename TReturn, typename... TArgs>
class FunctionView<TReturn(TArgs...)> final {
public:
  // This constructor should only exist if T& is invokable with the argument list TArgs, and T is
  // not itself a function view of the same type (to avoid conflicting with the implicit copy
  // constructor).
  //
  // Note that `addressof` is used here instead of `&` to avoid the case where 'x' overrides
  // operator&. Reference: https://en.cppreference.com/w/cpp/memory/addressof
  //
  // We const_cast here, to store it in a `void*`. In the case where we have a const functor, the
  // `T` type below will be set to `const Something`, so the `ForwardToFunctor` method will be
  // instantiated with `const Something` and the const will be added back in the reinterpret_cast,
  // so therefore it's safe.
  template <typename T,
            typename = std::enable_if_t<std::is_invocable_r_v<TReturn, T&, TArgs...> &&
                                        !std::is_same_v<std::decay_t<T>, FunctionView>>>
  FunctionView(T&& x) noexcept
  : ptr_{const_cast<void*>(reinterpret_cast<const void*>(std::addressof(x)))} {
    // Here we store a pointer to the functor object 'x' in 'ptr_', then set the forwarding function
    // pointer to an instantiation of the template function `ForwardToFunctor` for `T` (this
    // constructors template argument). When this is called, it will cast 'ptr_' back to the type of
    // 'x', then will call it.
    //
    // Note that lambdas and closures in C++ are implemented as functor objects with operator()
    // internally, so the type of T will be set to an internal compiler generated type representing
    // the lambda object.
    //
    // This is effectively type-erasure for the functor type T, which is the secret sauce that
    // allows FunctionView to work without specifying the lambda type in FunctionView's template
    // parameters.
    forwarding_function_ = ForwardToFunctor<T>;
  }

  decltype(auto) operator()(TArgs... xs) const {
    return forwarding_function_(ptr_, std::forward<TArgs>(xs)...);
  }

private:
  void* ptr_;
  TReturn (*forwarding_function_)(void*, TArgs...);

  template <typename T>
  static TReturn ForwardToFunctor(void* ptr, TArgs... args) {
    // Here, we cast the void ptr back to the original functor type, dereference it, then call it,
    // forwarding all the arguments.
    return (*reinterpret_cast<std::add_pointer_t<T>>(ptr))(std::forward<TArgs>(args)...);
  }
};

}  // namespace somnia