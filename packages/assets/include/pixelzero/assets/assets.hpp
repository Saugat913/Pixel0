#pragma once

#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/runtime.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pixelzero::assets {

struct DecodedImage {
    int width = 0;
    int height = 0;
    int channels = 4;
    std::vector<uint8_t> pixels;
};

struct AssetManifestEntry {
    std::string logical_path;
    std::string physical_path;
    std::string mime_type;
    size_t byte_size = 0;
};

class AssetBundle {
public:
    void register_memory_asset(std::string logical_path, std::vector<uint8_t> bytes, std::string mime_type = "application/octet-stream");
    void register_file_asset(std::string logical_path, std::string physical_path, std::string mime_type = "application/octet-stream");

    [[nodiscard]] Result<std::vector<uint8_t>> read_bytes_sync(std::string_view logical_path) const;

    // Async worker-thread image decode using vendored stb_image
    Promise<DecodedImage> load_image_async(Runtime& rt, std::string logical_path, CancellationToken cancel = {}) const;

    // Bilinear resize using vendored stb_image_resize2
    static Result<DecodedImage> resize_image(const DecodedImage& src, int dst_w, int dst_h);

private:
    std::unordered_map<std::string, std::vector<uint8_t>> memory_assets_;
    std::unordered_map<std::string, AssetManifestEntry> file_assets_;
};

} // namespace pixelzero::assets
