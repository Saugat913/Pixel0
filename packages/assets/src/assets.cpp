#include "pixelzero/assets/assets.hpp"

#include "stb_image.h"
#include "stb_image_resize2.h"

#include <fstream>

namespace pixelzero::assets {

void AssetBundle::register_memory_asset(std::string logical_path, std::vector<uint8_t> bytes, std::string /*mime_type*/) {
    memory_assets_[std::move(logical_path)] = std::move(bytes);
}

void AssetBundle::register_file_asset(std::string logical_path, std::string physical_path, std::string mime_type) {
    file_assets_[logical_path] = AssetManifestEntry{
        .logical_path = logical_path,
        .physical_path = std::move(physical_path),
        .mime_type = std::move(mime_type)
    };
}

Result<std::vector<uint8_t>> AssetBundle::read_bytes_sync(std::string_view logical_path) const {
    auto mit = memory_assets_.find(std::string(logical_path));
    if (mit != memory_assets_.end()) return mit->second;

    auto fit = file_assets_.find(std::string(logical_path));
    if (fit == file_assets_.end()) {
        return Err<std::vector<uint8_t>>(Status::NotFound("Asset not found in manifest"));
    }
    std::ifstream in(fit->second.physical_path, std::ios::binary | std::ios::ate);
    if (!in) {
        return Err<std::vector<uint8_t>>(Status::Error(ErrorDomain::Asset, 2, "Failed to open asset file"));
    }
    auto sz = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    in.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

Promise<DecodedImage> AssetBundle::load_image_async(Runtime& rt, std::string logical_path, CancellationToken cancel) const {
    auto raw_res = read_bytes_sync(logical_path);
    if (!raw_res.has_value()) {
        return Promise<DecodedImage>::rejected(raw_res.error());
    }
    return rt.run_async<DecodedImage>([bytes = std::move(raw_res.value())]() -> Result<DecodedImage> {
        int w = 0, h = 0, ch = 0;
        stbi_uc* decoded = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &ch, 4);
        if (!decoded) {
            return Err<DecodedImage>(Status::Error(ErrorDomain::Asset, 3, "stb_image failed to decode asset"));
        }
        DecodedImage img;
        img.width = w;
        img.height = h;
        img.channels = 4;
        img.pixels.assign(decoded, decoded + static_cast<size_t>(w) * h * 4);
        stbi_image_free(decoded);
        return img;
    }, cancel);
}

Result<DecodedImage> AssetBundle::resize_image(const DecodedImage& src, int dst_w, int dst_h) {
    if (src.pixels.empty() || src.width <= 0 || src.height <= 0 || dst_w <= 0 || dst_h <= 0) {
        return Err<DecodedImage>(Status::InvalidArgument("Invalid image dimensions for resize"));
    }
    DecodedImage out;
    out.width = dst_w;
    out.height = dst_h;
    out.channels = 4;
    out.pixels.resize(static_cast<size_t>(dst_w) * dst_h * 4);
    if (!stbir_resize_uint8_linear(src.pixels.data(), src.width, src.height, src.width * 4,
                                   out.pixels.data(), dst_w, dst_h, dst_w * 4, STBIR_RGBA)) {
        return Err<DecodedImage>(Status::Error(ErrorDomain::Asset, 4, "Image resize failed"));
    }
    return out;
}

} // namespace pixelzero::assets
