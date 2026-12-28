#pragma once
#include "strfast.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>

namespace str {
inline std::ostream &operator<<(std::ostream &os, const string &s) {
  return os.write(s.c_str(), static_cast<std::streamsize>(s.size()));
}
}

struct timeapi {
  std::chrono::high_resolution_clock::time_point in;
  std::chrono::high_resolution_clock::time_point out;
  double elp() const {
    std::chrono::duration<double> elpd = (out - in);
    return elpd.count();
  }
};

inline timeapi tapi;
inline bool is_binary_file = false;
using Ctime = std::chrono::high_resolution_clock;

inline void about_app() {
  str::is_colored_buffer = true;
  const str::string c = str::string::push_color_rgba(str::ct(73, 73, 93));
  const str::string e = str::string::colorEnd();

  static constexpr const char *lines[] = {
      " ---------------------------------------------------- \n",
      "                                                      \n",
      "    search - test string_fast api writtein to C++     \n",
      "    Instruction: (supported only x86-64)              \n",
      "    compilers: All (MSVC,GCC,Clang)                   \n",
      "    OS: All (Windows,Linux,Mac OS)                    \n",
      "                                                      \n",
      " ---------------------------------------------------- \n",
      "                                                      \n",
      "    writtein by HCPP20334                             \n",
      "    github: https://github.com/hcpp20334              \n",
      "                                                      \n",
      " ---------------------------------------------------- \n",
  };
  for (const char *l : lines)
    std::cout << c << l << e;
}

inline void search_unit(char **argv) {
  if (!argv[1][0] || !argv[2][0])
    return;

  std::ifstream fo(argv[1], is_binary_file ? std::ios::binary : std::ios::in);
  if (!fo.is_open()) {
    std::cout << "[-] err: file error!\n";
    return;
  }
  std::cout << "[+] " << argv[1] << " opened\n";

  fo.seekg(0, std::ios::end);
  const std::streamoff file_size = fo.tellg();
  fo.seekg(0, std::ios::beg);
  fo.clear();
  if (file_size < 0) {
    std::cout << "[-] err: can't get file size!\n";
    return;
  }
  const size_t size = static_cast<size_t>(file_size);
  std::cout << "[+] " << argv[1] << " size: " << size << "bytes\n";

  str::string text;
  text.resize(size);
  fo.read(text.data(), static_cast<std::streamsize>(size));
  text.resize(static_cast<size_t>(fo.gcount()));
  std::cout << "[+] buffer alloc=" << text.size() << "\n";

  const str::string needle = argv[2];
  tapi.in = Ctime::now();
  const str::pos sp = text.indexStr(needle);
  tapi.out = Ctime::now();
  std::cout << "[=] " << std::fixed << std::setprecision(9) << "indexStr elp "
            << tapi.elp() << "s\n";

  if (sp.get(0) == -1 && sp.get(1) == -1) {
    std::cout << "[-] " << argv[2] << " not found!\n";
    return;
  }

  const char *p = text.c_str();
  const size_t f = static_cast<size_t>(sp.get(0));
  const size_t e = static_cast<size_t>(sp.get(1));

  size_t match_line = 1;
  for (size_t i = 0; i < f; ++i) {
    if (p[i] == '\n')
      ++match_line;
  }

  size_t win_start = f;
  while (win_start > 0 && p[win_start - 1] != '\n')
    --win_start;

  size_t lines_back = 0;
  while (win_start > 0 && lines_back < 10) {
    --win_start;
    while (win_start > 0 && p[win_start - 1] != '\n')
      --win_start;
    ++lines_back;
  }

  size_t win_end = e;
  while (win_end < text.size() && p[win_end] != '\n')
    ++win_end;

  str::string slice(p + win_start, win_end - win_start);
  const str::string spout = slice.mark(str::pos(
      static_cast<int64_t>(f - win_start),
      static_cast<int64_t>(e - win_start)));

  std::cout << "[+] " << argv[2] << " success line: " << match_line
            << " position:( " << f << "," << e << " )\n";
  std::cout << "\n--- RESULT ---------------------------------\n";

  size_t cur_line = match_line - lines_back;
  const char *sp_ptr = spout.c_str();
  const size_t sp_len = spout.size();
  size_t pos_i = 0;
  while (pos_i <= sp_len) {
    size_t nl = pos_i;
    while (nl < sp_len && sp_ptr[nl] != '\n')
      ++nl;
    std::cout << std::setw(6) << cur_line << " | ";
    std::cout.write(sp_ptr + pos_i, static_cast<std::streamsize>(nl - pos_i));
    std::cout << '\n';
    if (nl >= sp_len)
      break;
    pos_i = nl + 1;
    ++cur_line;
  }

  std::cout << "--- END ------------------------------------\n";
}