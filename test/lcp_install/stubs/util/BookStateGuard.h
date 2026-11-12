#pragma once
#include <string>
bool bookStateDefinitelyAbsent(const std::string& path);
bool bookStateDefinitelyAbsentExceptBook(const std::string& path);
bool bookStateDefinitelyAbsentExceptBookAndKey(const std::string& path);
