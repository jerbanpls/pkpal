// SPDX-License-Identifier: GPL-3.0-or-later
// caps:u (album reading) and mii:u (see misc.cpp; caps:su is in album.cpp).
#include "misc_internal.h"

namespace nxrt::services::miscsvc {

namespace {

// ---- caps:u (caps:su is in album.cpp) --------------------------------------------------------------------------------------------
// Album reading: lists are empty (the game main imports no album list or load function, only nn::album::SaveScreenshot).
CommandFn album_list() {
    return [](Incoming& req, Outgoing& rsp) -> uint32_t {
        zero_buffer(req.output(0));
        rsp.put<uint64_t>(0);
        return 0;
    };
}

}  // namespace

std::shared_ptr<Service> make_album_app() {
    return make_iface("IAlbumApplicationService", [](Service& s) {
        s.on(32, "SetShimLibraryVersion", accept("caps", "SetShimLibraryVersion"));
        s.on(102, "GetAlbumFileList0AafeAruidDeprecated", album_list());
        s.on(103, "DeleteAlbumFileByAruid", accept("caps", "DeleteAlbumFileByAruid"));
        s.on(104, "GetAlbumFileSizeByAruid", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint64_t>(0);
            return 0;
        });
        s.on(105, "DeleteAlbumFileByAruidForDebug", accept("caps", "DeleteAlbumFileByAruidForDebug"));
        s.on(110, "LoadAlbumScreenShotImageByAruid", accept("caps", "LoadAlbumScreenShotImageByAruid"));
        s.on(120, "LoadAlbumScreenShotThumbnailImageByAruid", accept("caps", "LoadAlbumScreenShotThumbnailImageByAruid"));
        s.on(130, "PrecheckToCreateContentsByAruid", accept("caps", "PrecheckToCreateContentsByAruid"));
        s.on(140, "GetAlbumFileList1AafeAruidDeprecated", album_list());
        s.on(141, "GetAlbumFileList2AafeUidAruidDeprecated", album_list());
        s.on(142, "GetAlbumFileList3AaeAruidDeprecated", album_list());
    });
}

namespace {

// ---- mii:u ------------------------------------------------------------------------------------------------------------------------
// The shared Mii database is empty. Count and get answer zero; the default and random builders return an all-zero CharInfo (the
// real default Mii data is not reproduced here).
std::shared_ptr<Service> make_mii_database() {
    return make_iface("IDatabaseService", [](Service& s) {
        s.on(0, "IsUpdated", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(1, "IsFullDatabase", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        const CommandFn count = [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<int32_t>(0);
            return 0;
        };
        s.on(2, "GetCount", count);
        const CommandFn get = [](Incoming& req, Outgoing& rsp) -> uint32_t {
            zero_buffer(req.output(0));
            rsp.put<int32_t>(0);
            return 0;
        };
        s.on(3, "Get", get);
        s.on(4, "Get1", get);
        s.on(8, "Get2", get);
        s.on(9, "Get3", get);
        // UpdateLatest / UpdateLatest1: nothing is stored, so the Mii that was given comes back unchanged.
        const CommandFn latest = [](Incoming& req, Outgoing& rsp) -> uint32_t {
            if (req.args.size() >= kCharInfoSize) {
                rsp.bytes.insert(rsp.bytes.end(), req.args.data(), req.args.data() + kCharInfoSize);
            } else {
                rsp.bytes.resize(rsp.bytes.size() + kCharInfoSize, 0);
            }
            return 0;
        };
        s.on(5, "UpdateLatest", latest);
        s.on(10, "UpdateLatest1", latest);
        s.on(6, "BuildRandom", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.bytes.resize(rsp.bytes.size() + kCharInfoSize, 0);
            return 0;
        });
        s.on(7, "BuildDefault", [](Incoming& req, Outgoing& rsp) -> uint32_t {
            if (req.read<uint32_t>(0) >= 6) return kMiiInvalidArgument;   // six defaults
            rsp.bytes.resize(rsp.bytes.size() + kCharInfoSize, 0);
            return 0;
        });
        s.on(11, "FindIndex", refuse(kMiiNotFound, "mii", "FindIndex"));
        s.on(21, "GetIndex", refuse(kMiiNotFound, "mii", "GetIndex"));
        s.on(12, "Move", accept("mii", "Move"));
        s.on(13, "AddOrReplace", accept("mii", "AddOrReplace"));
        s.on(14, "Delete", accept("mii", "Delete"));
        s.on(15, "DestroyFile", accept("mii", "DestroyFile"));
        s.on(16, "DeleteFile", accept("mii", "DeleteFile"));
        s.on(17, "Format", accept("mii", "Format"));
        s.on(18, "Import", accept("mii", "Import"));
        s.on(19, "Export", accept("mii", "Export"));
        s.on(20, "IsBrokenDatabaseWithClearFlag", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put<uint8_t>(0);
            return 0;
        });
        s.on(22, "SetInterfaceVersion", accept("mii", "SetInterfaceVersion"));
        s.on(23, "Convert", accept("mii", "Convert"));
        s.on(24, "ConvertCoreDataToCharInfo", accept("mii", "ConvertCoreDataToCharInfo"));
        s.on(25, "ConvertCharInfoToCoreData", accept("mii", "ConvertCharInfoToCoreData"));
        s.on(26, "Append", accept("mii", "Append"));
    });
}

}  // namespace

std::shared_ptr<Service> make_mii_static() {
    return make_iface("IStaticService", [](Service& s) {
        s.on(0, "GetDatabaseService", [](Incoming&, Outgoing& rsp) -> uint32_t {
            rsp.put_service(make_mii_database());
            return 0;
        });
    });
}

}  // namespace nxrt::services::miscsvc
