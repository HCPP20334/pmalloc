#include "search.hpp"
#include "strfast.hpp"

#define COMPILED_WINDOWS
void error_argv() {
  about_app();
  std::cout << "error: arguments falled\n";
  std::cout << "usage:\n      search <filename> <text> <flag0> "
               "<flag1>\nexample:\n      "
               "search text.txt Hello --binary --colored\n"
               "search text.txt Hello --nobinary --nocolored\n      ";
}

int main(int argc, char **argv) {
  if (argc < 3) {
    error_argv();
    return 1;
  }

//std::fputs("\x1b[2J\x1b[H", stdout);

  for (int i = 3; i < argc; ++i) {
    if (std::strcmp(argv[i], "--nobinary") == 0) {
      is_binary_file = false;
    } else if (std::strcmp(argv[i], "--binary") == 0) {
      is_binary_file = true;
    } else if (std::strcmp(argv[i], "--colored") == 0) {
      str::is_colored_buffer = true;
    } else if (std::strcmp(argv[i], "--nocolored") == 0) {
      str::is_colored_buffer = false;
    }
  }

  search_unit(argv);
  return 0;
}