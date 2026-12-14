// SPDX-License-Identifier: GPL-2.0-or-later
// See LICENSE in the repository root for license terms.
// Protocol behavior adapted from OpenPrinting/foo2zjs.
#include "lj1005/protocol.hpp"
extern "C" {
#include "jbig.h"
}
#include <algorithm>
#include <array>
#include <exception>
#include <span>
#include <stdexcept>
#include <utility>

namespace Lj1005 {
    using namespace Protocol;

    namespace {
        void AppendBE16(Bytes& b, std::uint16_t n) {
            b.push_back(static_cast<std::uint8_t>(n >> 8));
            b.push_back(static_cast<std::uint8_t>(n));
        }

        void AppendBE32(Bytes& b, std::uint32_t n) {
            AppendBE16(b, static_cast<std::uint16_t>(n >> 16));
            AppendBE16(b, static_cast<std::uint16_t>(n));
        }

        std::size_t RasterSize(std::uint32_t w, std::uint32_t h) {
            if (!w || !h || w > MAX_RASTER_DIMENSION_PIXELS || h > MAX_RASTER_DIMENSION_PIXELS)
                throw std::runtime_error("Raster dimensions outside supported 1..10000 range");
            const auto size = std::size_t((w + 7) / 8) * h;
            if (size > MAX_RASTER_BYTES)
                throw std::runtime_error("Raster exceeds memory limit");
            return size;
        }

        void ValidateRaster(const Raster& r) {
            if (r.pixels.size() != RasterSize(r.width, r.height))
                throw std::runtime_error("Raster byte count does not match dimensions");
        }

        using Item = std::pair<std::uint32_t, std::uint32_t>;

        void AppendChunk(Bytes& b, std::uint32_t type, std::span<const Item> items = {},
                         std::span<const std::uint8_t> payload = {}) {
            AppendBE32(b, static_cast<std::uint32_t>(RECORD_HEADER_BYTES + items.size() * UNSIGNED_ITEM_BYTES +
                                                     payload.size()));
            AppendBE32(b, type);
            AppendBE32(b, static_cast<std::uint32_t>(items.size()));
            AppendBE16(b, 0);
            AppendBE16(b, RECORD_SIGNATURE);
            for (auto [tag, value] : items) {
                AppendBE32(b, UNSIGNED_ITEM_BYTES);
                AppendBE16(b, static_cast<std::uint16_t>(tag));
                b.push_back(UNSIGNED_ITEM_TYPE);
                b.push_back(0);
                AppendBE32(b, value);
            }
            b.insert(b.end(), payload.begin(), payload.end());
        }

        struct Compressed {
            Bytes data;
            std::exception_ptr error;
        };

        void Collect(unsigned char* p, std::size_t n, void* context) noexcept {
            auto& c = *static_cast<Compressed*>(context);
            if (c.error)
                return;
            try {
                if (n > MAX_COMPRESSED_BYTES || c.data.size() > MAX_COMPRESSED_BYTES - n)
                    throw std::runtime_error("Compressed data exceeds memory limit");
                c.data.insert(c.data.end(), p, p + n);
            }
            catch (...) {
                c.error = std::current_exception();
            }
        }

    }

    Bytes BeginDocument() {
        Bytes b(MAGIC.begin(), MAGIC.end());
        const std::array<Item, DOCUMENT_ITEMS> items{{{ItemTag::DOCUMENT_COLLATE, UNCOLLATED},
                                                      {ItemTag::DOCUMENT_DUPLEX, SIMPLEX},
                                                      {ItemTag::PAGE_COUNT, 0},
                                                      {ItemTag::QUANTITY, DOCUMENT_QUANTITY}}};
        AppendChunk(b, Record::START_DOCUMENT, items);
        return b;
    }

    Raster PlaceOnSheet(const Raster& r, std::uint32_t width, std::uint32_t height, std::uint32_t x, std::uint32_t y,
                        std::int32_t shiftX, std::int32_t shiftY) {
        ValidateRaster(r);
        const auto size = RasterSize(width, height);
        if (x > width || y > height || r.width > width - x || r.height > height - y)
            throw std::runtime_error("Printable raster does not fit the physical sheet");
        Raster sheet{width, height, Bytes(size, 0)};
        const auto fromStride = (r.width + 7) / 8, toStride = (width + 7) / 8;
        const auto left = std::int64_t(x) + shiftX, top = std::int64_t(y) + shiftY;
        const auto firstRow = std::max<std::int64_t>(0, -top), lastRow = std::min<std::int64_t>(r.height, height - top);
        const auto firstCol = std::max<std::int64_t>(0, -left), lastCol = std::min<std::int64_t>(r.width, width - left);
        for (auto row = firstRow; row < lastRow; ++row)
            for (auto col = firstCol; col < lastCol; ++col)
                if (r.pixels[std::size_t(row) * fromStride + col / 8] & (0x80u >> (col % 8)))
                    sheet.pixels[std::size_t(row + top) * toStride + (col + left) / 8] |=
                        static_cast<std::uint8_t>(0x80u >> ((col + left) % 8));
        return sheet;
    }

    Bytes EncodePage(const Raster& r, const PageOptions& o, std::uint32_t page) {
        ValidateRaster(r);
        if (!page || !o.copies || o.copies > MAX_COPIES || (o.paper != LETTER_PAPER && o.paper != A4_PAPER))
            throw std::runtime_error("Only A4/Letter and 1..999 copies are supported");
        if (o.offsetX > MAX_RASTER_DIMENSION_PIXELS || o.offsetY > MAX_RASTER_DIMENSION_PIXELS)
            throw std::runtime_error("Invalid page offset");
        if (o.dpi != RESOLUTION_DPI && o.dpi != DRAFT_RESOLUTION_DPI)
            throw std::runtime_error("Only 300 and 600 dpi are supported");
        // JBIG-KIT's C API takes a mutable pointer. Own a copy and clear unused tail bits.
        Bytes pixels = r.pixels;
        if (r.width % 8)
            for (std::uint32_t y = 0; y < r.height; ++y)
                pixels[(y + 1) * ((r.width + 7) / 8) - 1] &= static_cast<std::uint8_t>(0xffu << (8 - r.width % 8));
        unsigned char* planes[]{pixels.data()};
        Compressed c;
        jbg_enc_state state{};
        jbg_enc_init(&state, r.width, r.height, MONOCHROME_PLANES, planes, Collect, &c);
        jbg_enc_options(&state, JBG_ILEAVE | JBG_SMID, JBG_DELAY_AT | JBG_LRLTWO | JBG_TPDON | JBG_TPBON | JBG_DPON,
                        JBIG_STRIPE_HEIGHT, JBIG_ADAPTIVE_TEMPLATE_X, JBIG_ADAPTIVE_TEMPLATE_Y);
        jbg_enc_out(&state);
        jbg_enc_free(&state);
        if (c.error)
            std::rethrow_exception(c.error);
        if (c.data.size() <= JBIG_HEADER_BYTES)
            throw std::runtime_error("JBIG encoder produced no image data");
        std::vector<Item> items{{ItemTag::ECONOMY_MODE, o.economode ? ECONOMY_ENABLED : ECONOMY_DISABLED},
                                {ItemTag::RESOLUTION_ENHANCEMENT, o.ret ? ENHANCEMENT_ENABLED : ENHANCEMENT_DISABLED},
                                {ItemTag::VIDEO_WIDTH, r.width},
                                {ItemTag::VIDEO_HEIGHT, r.height},
                                {ItemTag::BITS_PER_PIXEL, MONOCHROME_BITS_PER_PIXEL},
                                {ItemTag::RASTER_WIDTH, r.width},
                                {ItemTag::RASTER_HEIGHT, r.height}};
        if (o.offsetX)
            items.emplace_back(ItemTag::OFFSET_X, o.offsetX);
        if (o.offsetY)
            items.emplace_back(ItemTag::OFFSET_Y, o.offsetY);
        const std::array<Item, 10> rest{{{ItemTag::CUSTOM_WIDTH, 0},
                                         {ItemTag::CUSTOM_HEIGHT, 0},
                                         {ItemTag::IMAGE_ENTITIES, MONOCHROME_PLANES},
                                         {ItemTag::RESOLUTION_X, o.dpi},
                                         {ItemTag::RESOLUTION_Y, o.dpi},
                                         {ItemTag::PAPER_SOURCE, o.source},
                                         {ItemTag::COPIES, o.copies},
                                         {ItemTag::PAPER, o.paper},
                                         {ItemTag::MEDIA_TYPE, PLAIN_MEDIA},
                                         {ItemTag::PAGE_NUMBER, page}}};
        items.insert(items.end(), rest.begin(), rest.end());
        Bytes b;
        AppendChunk(b, Record::START_PAGE, items);
        AppendChunk(b, Record::JBIG_HEADER, {}, std::span(c.data).first(JBIG_HEADER_BYTES));
        // The 1005 PPD selects -P: no START_PLANE / END_PLANE records.
        for (std::size_t pos = JBIG_HEADER_BYTES; pos < c.data.size();) {
            const auto n = std::min<std::size_t>(JBIG_CHUNK_BYTES, c.data.size() - pos);
            Bytes payload(c.data.begin() + pos, c.data.begin() + pos + n);
            pos += n;
            if (pos == c.data.size())
                payload.resize((n + JBIG_ALIGNMENT_BYTES - 1) / JBIG_ALIGNMENT_BYTES * JBIG_ALIGNMENT_BYTES +
                                   JBIG_PADDING_BYTES,
                               0);
            AppendChunk(b, Record::JBIG_DATA, {}, payload);
        }
        AppendChunk(b, Record::END_JBIG);
        AppendChunk(b, Record::END_PAGE);
        return b;
    }

    Bytes EndDocument() {
        Bytes b;
        AppendChunk(b, Record::END_DOCUMENT);
        return b;
    }
}
