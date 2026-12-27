/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include "diagnostics.h"
#include <cstdlib>
#include <share.h>
#include <string>
namespace bc250::umd {
// Host tests only: the lines with one beginning that this module writes to the driver log while the object lives.
// The log then goes to a file in the current directory. Each read opens that file again, because the log writes past
// the buffer of its own stream.
class LogLines {
public:
    explicit LogLines(const char *head) : head_(head),before_(amdgpu_wddm_log::detail::sink()),file_(open("wb")) {
        amdgpu_wddm_log::detail::sink()={file_,0,0};
    }
    ~LogLines() {
        amdgpu_wddm_log::detail::sink()=before_;
        std::fclose(file_);
        std::remove(kName);
    }
    LogLines(const LogLines &)=delete;
    LogLines &operator=(const LogLines &)=delete;
    unsigned count() const { return scan(nullptr); }
    std::string last() const { std::string line; scan(&line); return line; }
private:
    static constexpr const char *kName="log-lines-test.txt";
    static FILE *open(const char *mode) {
        FILE *const file=_fsopen(kName,mode,_SH_DENYNO);
        if (!file) { std::printf("FAIL no file for the log lines\n"); std::exit(1); }
        return file;
    }
    unsigned scan(std::string *last) const {
        FILE *const in=open("rb");
        unsigned lines=0;
        char line[2048];
        while (std::fgets(line,sizeof(line),in)) {
            if (std::strncmp(line,head_.c_str(),head_.size())) continue;
            ++lines;
            if (last) *last=line;
        }
        std::fclose(in);
        return lines;
    }
    const std::string head_;
    const amdgpu_wddm_log::detail::Sink before_;
    FILE *const file_;
};
}
