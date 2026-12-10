#include "dialogs.hpp"

#include "loop.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

void Dialogs::install(vw::App& app, std::size_t slots) {
  slots_.resize(slots);
  for (std::size_t index = 0; index < slots; ++index)
    app.surface([this, index](vw::Ui& ui) {
      if (index < slots_.size() && slots_[index] && slots_[index]->build) slots_[index]->build(ui);
    });
}

std::uint64_t Dialogs::show(Build build) {
  const std::uint64_t id = next_++;
  waiting_.push_back({id, std::move(build)});
  place();
  return id;
}

void Dialogs::close(std::uint64_t id) {
  loop_.post([this, id] {
    for (auto& slot : slots_)
      if (slot && slot->id == id) slot.reset();
    std::erase_if(waiting_, [id](const Entry& entry) { return entry.id == id; });
    // Fill the slot a pass later, so the old window unmaps instead of being reused.
    loop_.post([this] { place(); });
  });
}

void Dialogs::place() {
  for (auto& slot : slots_) {
    if (waiting_.empty()) return;
    if (slot) continue;
    slot = std::move(waiting_.front());
    waiting_.pop_front();
  }
}

std::string file_uri(const std::filesystem::path& path) {
  std::string uri = "file://";
  for (const unsigned char c : path.string()) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '/' || c == '-' || c == '_' || c == '.' || c == '~';
    if (plain) {
      uri += static_cast<char>(c);
    } else {
      char escaped[4];
      std::snprintf(escaped, sizeof(escaped), "%%%02X", c);
      uri += escaped;
    }
  }
  return uri;
}

std::filesystem::path write_temporary(std::string_view bytes, std::string_view extension) {
  const char* runtime = std::getenv("XDG_RUNTIME_DIR");
  const std::filesystem::path directory = runtime != nullptr && *runtime != '\0' ? runtime : "/tmp";
  std::string name = (directory / "zwwm-screenshot-XXXXXX").string() + "." + std::string(extension);
  const int fd = mkstemps(name.data(), static_cast<int>(extension.size() + 1));
  if (fd < 0) return {};
  bool written = fchmod(fd, S_IRUSR | S_IWUSR) == 0;
  for (std::size_t done = 0; written && done < bytes.size();) {
    const ssize_t count = write(fd, bytes.data() + done, bytes.size() - done);
    if (count <= 0) written = false;
    else done += static_cast<std::size_t>(count);
  }
  written = close(fd) == 0 && written;
  if (written) return name;
  unlink(name.c_str());
  return {};
}
