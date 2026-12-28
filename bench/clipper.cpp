#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <cstdint>
#include <cstdlib>

void write_l(const std::string& c) {
    std::printf("clipper::%s\n", c.c_str());
}

void error_l(const char* t) {
    std::fprintf(stderr, "%s", t);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        error_l("usage: clipper <inFile> <multiplier>\n");
        return 1;
    }

    std::string inFile = argv[1];
    if (inFile.empty()) {
        error_l("file empty()!\n");
        return 1;
    }

    uint64_t multiplier = 0;
    try {
        multiplier = std::stoull(argv[2]);
    } catch (...) {
        error_l("bad multiplier!\n");
        return 1;
    }
    if (multiplier == 0) {
        error_l("Multiplier == 0!\n");
        return 1;
    }

    std::string buf;
    {
        std::ifstream file(inFile, std::ios::binary);
        if (!file) {
            error_l("cannot open input file!\n");
            return 1;
        }

        // Вариант 1: через seekg/tellg + один read()
        file.seekg(0, std::ios::end);
        std::streampos endPos = file.tellg();
        file.seekg(0, std::ios::beg);

        if (endPos > 0) {
            buf.resize(static_cast<size_t>(endPos));
            file.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            buf.resize(static_cast<size_t>(file.gcount()));
        } else {
            // Вариант 2: чанками, буфер в куче (не на стеке!)
            std::vector<char> tmp(1024 * 1024); // 1 MB в heap
            while (file) {
                file.read(tmp.data(), static_cast<std::streamsize>(tmp.size()));
                std::streamsize got = file.gcount();
                if (got > 0) {
                    buf.append(tmp.data(), static_cast<size_t>(got));
                }
            }
        }
    }

    write_l("buffer size input=" + std::to_string(buf.size()));
    if (buf.empty()) {
        error_l("input buffer is empty!\n");
        return 1;
    }

    uint64_t totalOut = static_cast<uint64_t>(buf.size()) * multiplier;
    write_l("multiplier x" + std::to_string(multiplier) +
            " theoretical size " + std::to_string(totalOut) + " bytes");

    std::cout << " clipper test\nfilename out:";
    std::string outFile;
    if (!(std::cin >> outFile) || outFile.empty()) {
        error_l("output filename empty!\n");
        return 1;
    }

    {
        std::ofstream fileO(outFile, std::ios::binary | std::ios::trunc);
        if (!fileO) {
            error_l("cannot open output file!\n");
            return 1;
        }

        for (uint64_t i = 0; i < multiplier; ++i) {
            fileO.write(buf.data(), static_cast<std::streamsize>(buf.size()));
            if (!fileO) {
                error_l("write error!\n");
                return 1;
            }
        }
    }

    write_l("output buffer size " + std::to_string(totalOut));
    return 0;
}
