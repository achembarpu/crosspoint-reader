#pragma once
#include <memory>
#include <utility>
template <class T, class... Args>
std::unique_ptr<T> makeUniqueNoThrow(Args&&... args) {
  return std::unique_ptr<T>(new T(std::forward<Args>(args)...));
}
