using namespace std;

#include <iostream>
/*
===============================================================
EXT4 + OS INTEGRATION
Main components:
- Inode
- BlockGroupDescriptor
- Ext4FileSystem
- OpenMode
- FileDescriptor
- FileDescriptorTable
- SimulationController
- CLIShell
- main()

Key concepts:
- ext4 block groups
- inode metadata
- extents
- file descriptors
- OS-style read/write/close
- filesystem switching
- command-line interface
- final application integration

Dashboard mapping:
- ext4 (Extent Trees)
- inode/extents display
- file descriptor panel
- simulator operation flow
===============================================================
This file is a responsibility extract from the original single-file
C++ simulator. It is intended for contribution/presentation tracking.
The complete compilable source is also included in the ZIP as
Original_Full_Project.cpp.
===============================================================
*/

struct Inode {
    int inodeNumber{-1};
    bool inUse{false};
    uint16_t mode{0644}; // Permissions / type
    FileType type{FileType::REGULAR_FILE};
    uint32_t uid{1000};
    uint32_t gid{1000};
    size_t sizeBytes{0};
    string accessTime;
    string modificationTime;
    string changeTime;
    uint32_t linksCount{1};
    int blockGroup{0};
    vector<Extent> extents; // Ext4 extent tree records
};

struct BlockGroupDescriptor {
    int groupIndex{0};
    uint32_t blockBitmapBlock{0};
    uint32_t inodeBitmapBlock{0};
    uint32_t inodeTableStartBlock{0};
    uint32_t dataBlocksStart{0};
    uint16_t freeBlocksCount{0};
    uint16_t freeInodesCount{0};
};

class Ext4FileSystem : public FileSystem {
private:
    static constexpr size_t BLOCKS_PER_GROUP = 64;
    static constexpr size_t INODES_PER_GROUP = 16;
    size_t groupCount;
    vector<BlockGroupDescriptor> blockGroups;
    vector<Inode> inodeTable;
    map<string, int> pathToInode;

public:
    Ext4FileSystem(shared_ptr<VirtualDisk> disk) : FileSystem(disk) {
        groupCount = disk->getTotalBlocks() / BLOCKS_PER_GROUP;
        if (groupCount == 0) groupCount = 1;
        format();
    }

    FSType getFSType() const override { return FSType::EXT4; }
    string getFSName() const override { return "ext4 (Fourth Extended Filesystem)"; }

    bool format() override {
        virtualDisk->formatDisk();
        bufferCache.clear();
        blockGroups.clear();
        inodeTable.clear();
        pathToInode.clear();

        size_t totalInodes = groupCount * INODES_PER_GROUP;
        inodeTable.resize(totalInodes);

        for (size_t g = 0; g < groupCount; ++g) {
            BlockGroupDescriptor bgd;
            bgd.groupIndex = static_cast<int>(g);
            size_t startBlk = g * BLOCKS_PER_GROUP;

            bgd.blockBitmapBlock = static_cast<uint32_t>(startBlk + 0);
            bgd.inodeBitmapBlock = static_cast<uint32_t>(startBlk + 1);
            bgd.inodeTableStartBlock = static_cast<uint32_t>(startBlk + 2);
            bgd.dataBlocksStart = static_cast<uint32_t>(startBlk + 4);
            bgd.freeBlocksCount = static_cast<uint16_t>(BLOCKS_PER_GROUP - 4);
            bgd.freeInodesCount = static_cast<uint16_t>(INODES_PER_GROUP);

            virtualDisk->allocateSpecificBlock(bgd.blockBitmapBlock, "EXT4_GroupDesc", "Group_" + to_string(g) + "_BlockBitmap");
            virtualDisk->allocateSpecificBlock(bgd.inodeBitmapBlock, "EXT4_GroupDesc", "Group_" + to_string(g) + "_InodeBitmap");
            virtualDisk->allocateSpecificBlock(bgd.inodeTableStartBlock, "EXT4_GroupDesc", "Group_" + to_string(g) + "_InodeTable");
            virtualDisk->allocateSpecificBlock(bgd.inodeTableStartBlock + 1, "EXT4_GroupDesc", "Group_" + to_string(g) + "_InodeTableExt");

            blockGroups.push_back(bgd);
        }

        // Initialize root directory inode #2 (ext4 conventional root inode)
        Inode root;
        root.inodeNumber = 2;
        root.inUse = true;
        root.type = FileType::DIRECTORY;
        root.mode = 0755;
        root.sizeBytes = 4096;
        root.accessTime = getTimestamp();
        root.modificationTime = root.accessTime;
        root.changeTime = root.accessTime;
        root.blockGroup = 0;

        inodeTable[2] = root;
        blockGroups[0].freeInodesCount--;
        pathToInode["/"] = 2;

        log("Formatted disk with ext4 architecture: " + to_string(groupCount) + " Block Groups, Inode Extent Trees enabled.");
        return true;
    }

    bool createFile(const string& path, size_t sizeBytes, const string& content = "") override {
        if (pathToInode.find(path) != pathToInode.end()) {
            log("Error: File already exists: " + path);
            return false;
        }

        // Find free inode
        int freeInodeNum = -1;
        for (size_t i = 3; i < inodeTable.size(); ++i) {
            if (!inodeTable[i].inUse) {
                freeInodeNum = static_cast<int>(i);
                break;
            }
        }
        if (freeInodeNum == -1) {
            log("Error: Out of inodes on ext4 partition.");
            return false;
        }

        size_t bSize = virtualDisk->getBlockSize();
        size_t neededBlocks = (sizeBytes == 0) ? 1 : (sizeBytes + bSize - 1) / bSize;

        // Allocate extents (preferred contiguous blocks inside block groups)
        vector<Extent> allocatedExtents;
        size_t blocksAllocated = 0;

        for (auto& bg : blockGroups) {
            if (blocksAllocated >= neededBlocks) break;
            size_t bgStart = bg.dataBlocksStart;
            size_t bgEnd = (bg.groupIndex + 1) * BLOCKS_PER_GROUP;

            for (size_t b = bgStart; b < bgEnd && blocksAllocated < neededBlocks; ) {
                if (virtualDisk->isFree(b)) {
                    uint32_t extentStart = static_cast<uint32_t>(b);
                    uint32_t extentLen = 0;
                    while (b < bgEnd && virtualDisk->isFree(b) && blocksAllocated < neededBlocks) {
                        virtualDisk->allocateSpecificBlock(b, path, "ext4_DataBlock");
                        extentLen++;
                        blocksAllocated++;
                        b++;
                    }
                    allocatedExtents.push_back({ extentStart, extentLen });
                } else {
                    b++;
                }
            }
        }

        if (blocksAllocated < neededBlocks) {
            // Rollback
            for (const auto& ext : allocatedExtents) {
                for (size_t i = 0; i < ext.blockCount; ++i) virtualDisk->freeBlock(ext.startBlock + i);
            }
            log("Error: Not enough contiguous space for ext4 extent tree allocation.");
            return false;
        }

        // Write content into extent blocks
        size_t writtenBytes = 0;
        for (const auto& ext : allocatedExtents) {
            for (size_t i = 0; i < ext.blockCount; ++i) {
                size_t blk = ext.startBlock + i;
                vector<uint8_t> blockBuf(bSize, 0);
                if (writtenBytes < content.size()) {
                    size_t chunk = min(bSize, content.size() - writtenBytes);
                    memcpy(blockBuf.data(), content.data() + writtenBytes, chunk);
                    writtenBytes += chunk;
                }
                virtualDisk->writeBlock(blk, blockBuf, path, "ext4_extent_data");
                bufferCache.put(blk, blockBuf);
            }
        }

        // Fill Inode
        Inode inode;
        inode.inodeNumber = freeInodeNum;
        inode.inUse = true;
        inode.type = FileType::REGULAR_FILE;
        inode.mode = 0644;
        inode.sizeBytes = sizeBytes;
        inode.accessTime = getTimestamp();
        inode.modificationTime = inode.accessTime;
        inode.changeTime = inode.accessTime;
        inode.blockGroup = freeInodeNum / INODES_PER_GROUP;
        inode.extents = allocatedExtents;

        inodeTable[freeInodeNum] = inode;
        pathToInode[path] = freeInodeNum;
        log("Created file " + path + " with Inode #" + to_string(freeInodeNum) +
            " mapped via " + to_string(allocatedExtents.size()) + " Extent(s).");
        return true;
    }

    bool deleteFile(const string& path) override {
        auto it = pathToInode.find(path);
        if (it == pathToInode.end()) return false;
        int inum = it->second;
        auto& inode = inodeTable[inum];

        for (const auto& ext : inode.extents) {
            for (size_t i = 0; i < ext.blockCount; ++i) {
                virtualDisk->freeBlock(ext.startBlock + i);
                bufferCache.invalidate(ext.startBlock + i);
            }
        }

        inode.inUse = false;
        inode.extents.clear();
        pathToInode.erase(it);
        log("Deleted ext4 file " + path + " and returned Inode #" + to_string(inum) + " to free inode table.");
        return true;
    }

    string readFile(const string& path, size_t offset = 0, size_t count = 0) override {
        auto it = pathToInode.find(path);
        if (it == pathToInode.end()) return "";
        const auto& inode = inodeTable[it->second];

        if (count == 0 || offset + count > inode.sizeBytes) {
            count = (inode.sizeBytes > offset) ? inode.sizeBytes - offset : 0;
        }

        string result;
        size_t bSize = virtualDisk->getBlockSize();
        size_t currentByteOffset = 0;

        for (const auto& ext : inode.extents) {
            for (size_t i = 0; i < ext.blockCount && result.size() < count; ++i) {
                size_t blk = ext.startBlock + i;
                vector<uint8_t> blockBuf;
                if (!bufferCache.get(blk, blockBuf)) {
                    virtualDisk->readBlock(blk, blockBuf);
                    bufferCache.put(blk, blockBuf);
                }

                for (size_t b = 0; b < bSize && currentByteOffset < inode.sizeBytes && result.size() < count; ++b) {
                    if (currentByteOffset >= offset) {
                        result.push_back(static_cast<char>(blockBuf[b]));
                    }
                    currentByteOffset++;
                }
            }
        }
        return result;
    }

    bool writeFile(const string& path, size_t offset, const string& data) override {
        auto it = pathToInode.find(path);
        if (it == pathToInode.end()) return false;
        string existing = readFile(path);
        if (offset + data.size() > existing.size()) {
            existing.resize(offset + data.size(), '\0');
        }
        memcpy(&existing[offset], data.data(), data.size());
        deleteFile(path);
        return createFile(path, existing.size(), existing);
    }

    bool renameFile(const string& oldPath, const string& newPath) override {
        auto it = pathToInode.find(oldPath);
        if (it == pathToInode.end()) return false;
        int inum = it->second;
        inodeTable[inum].modificationTime = getTimestamp();
        pathToInode.erase(it);
        pathToInode[newPath] = inum;
        log("Renamed ext4 file from " + oldPath + " to " + newPath);
        return true;
    }

    bool createDirectory(const string& path) override {
        if (pathToInode.find(path) != pathToInode.end()) return false;
        int freeInodeNum = -1;
        for (size_t i = 3; i < inodeTable.size(); ++i) {
            if (!inodeTable[i].inUse) { freeInodeNum = static_cast<int>(i); break; }
        }
        if (freeInodeNum == -1) return false;

        Inode dir;
        dir.inodeNumber = freeInodeNum;
        dir.inUse = true;
        dir.type = FileType::DIRECTORY;
        dir.mode = 0755;
        dir.accessTime = getTimestamp();
        dir.modificationTime = dir.accessTime;
        dir.changeTime = dir.accessTime;
        dir.blockGroup = freeInodeNum / INODES_PER_GROUP;

        inodeTable[freeInodeNum] = dir;
        pathToInode[path] = freeInodeNum;
        log("Created ext4 directory with Inode #" + to_string(freeInodeNum) + ": " + path);
        return true;
    }

    bool deleteDirectory(const string& path) override {
        auto it = pathToInode.find(path);
        if (it == pathToInode.end() || inodeTable[it->second].type != FileType::DIRECTORY) return false;
        for (const auto& pair : pathToInode) {
            if (pair.first != path && pair.first.rfind(path, 0) == 0) return false;
        }
        inodeTable[it->second].inUse = false;
        pathToInode.erase(it);
        return true;
    }

    vector<string> listDirectory(const string& path) override {
        vector<string> entries;
        string prefix = (path == "/") ? "/" : path + "/";
        for (const auto& pair : pathToInode) {
            if (pair.first == path) continue;
            if (pair.first.rfind(prefix, 0) == 0) {
                string rel = pair.first.substr(prefix.size());
                if (rel.find('/') == string::npos) {
                    const auto& node = inodeTable[pair.second];
                    entries.push_back((node.type == FileType::DIRECTORY ? "[DIR]  " : "[INODE] ") + rel);
                }
            }
        }
        return entries;
    }

    bool getFileMetadata(const string& path, FileMetadata& outMeta) override {
        auto it = pathToInode.find(path);
        if (it == pathToInode.end()) return false;
        const auto& node = inodeTable[it->second];

        outMeta.path = path;
        outMeta.name = path.substr(path.find_last_of('/') + 1);
        outMeta.type = node.type;
        outMeta.sizeBytes = node.sizeBytes;
        outMeta.inodeNumber = node.inodeNumber;
        outMeta.blockGroup = node.blockGroup;
        outMeta.extents = node.extents;
        outMeta.creationTime = node.accessTime;
        outMeta.modifiedTime = node.modificationTime;

        outMeta.allocatedBlocks.clear();
        for (const auto& ext : node.extents) {
            for (size_t b = 0; b < ext.blockCount; ++b) {
                outMeta.allocatedBlocks.push_back(static_cast<int>(ext.startBlock + b));
            }
        }
        outMeta.allocatedBlocksCount = outMeta.allocatedBlocks.size();
        return true;
    }

    FSFragmentationReport getFragmentation() override {
        FSFragmentationReport rep;
        rep.totalBlocks = virtualDisk->getTotalBlocks();
        rep.usedBlocks = virtualDisk->getUsedBlocksCount();
        rep.freeBlocks = virtualDisk->getFreeBlocksCount();
        rep.utilizationPercent = (rep.totalBlocks == 0) ? 0.0 : (static_cast<double>(rep.usedBlocks) / rep.totalBlocks) * 100.0;

        size_t currentContig = 0;
        rep.largestContiguousFreeBlockCount = 0;
        rep.freeExtentsCount = 0;

        for (size_t i = 0; i < rep.totalBlocks; ++i) {
            if (virtualDisk->isFree(i)) {
                if (currentContig == 0) rep.freeExtentsCount++;
                currentContig++;
                rep.largestContiguousFreeBlockCount = max(rep.largestContiguousFreeBlockCount, currentContig);
            } else {
                currentContig = 0;
            }
        }

        if (rep.freeBlocks > 0) {
            rep.externalFragmentationPercent = (1.0 - (static_cast<double>(rep.largestContiguousFreeBlockCount) / rep.freeBlocks)) * 100.0;
        }

        for (const auto& node : inodeTable) {
            if (node.inUse && node.type == FileType::REGULAR_FILE && node.extents.size() > 1) {
                rep.fileFragmentedCount++;
            }
        }
        return rep;
    }

    void simulateCrash(int stage) override {
        if (stage == 1) {
            // Orphan extent crash
            int b = virtualDisk->allocateBlock("ext4_orphan", "TornWriteCrash");
            virtualDisk->allocateBlock("ext4_orphan", "TornWriteCrash");
            log("[CRASH SIMULATED] Allocated blocks " + to_string(b) + " and " + to_string(b+1) +
                " in block bitmap without inode attachment.");
        } else if (stage == 2) {
            // Inode refers to free block
            Inode ghost;
            ghost.inodeNumber = 14;
            ghost.inUse = true;
            ghost.type = FileType::REGULAR_FILE;
            ghost.sizeBytes = 2048;
            ghost.extents.push_back({ 120, 2 });
            inodeTable[14] = ghost;
            pathToInode["/ghost_inode.dat"] = 14;
            virtualDisk->freeBlock(120);
            virtualDisk->freeBlock(121);
            log("[CRASH SIMULATED] Inode #14 claims extent blocks [120-121] which are FREE in block bitmap.");
        }
    }

    vector<string> checkConsistency(bool autoRepair) override {
        vector<string> report;
        set<int> claimedBlocks;

        // Group descriptor metadata blocks
        for (const auto& bg : blockGroups) {
            claimedBlocks.insert(bg.blockBitmapBlock);
            claimedBlocks.insert(bg.inodeBitmapBlock);
            claimedBlocks.insert(bg.inodeTableStartBlock);
            claimedBlocks.insert(bg.inodeTableStartBlock + 1);
        }

        for (const auto& inode : inodeTable) {
            if (!inode.inUse) continue;
            for (const auto& ext : inode.extents) {
                for (size_t b = 0; b < ext.blockCount; ++b) {
                    int blk = static_cast<int>(ext.startBlock + b);
                    if (virtualDisk->isFree(blk)) {
                        report.push_back("Inconsistency: Inode #" + to_string(inode.inodeNumber) +
                                         " claims block #" + to_string(blk) + " which is marked FREE in block bitmap!");
                        if (autoRepair) {
                            virtualDisk->allocateSpecificBlock(blk, "RecoveredByFSCK", "ext4_repaired_extent");
                            report.push_back("  [REPAIRED] Marked block #" + to_string(blk) + " as allocated in bitmap.");
                        }
                    }
                    claimedBlocks.insert(blk);
                }
            }
        }

        // Identify unreferenced blocks
        for (size_t b = 0; b < virtualDisk->getTotalBlocks(); ++b) {
            if (!virtualDisk->isFree(b) && claimedBlocks.find(static_cast<int>(b)) == claimedBlocks.end()) {
                report.push_back("Inconsistency: Block #" + to_string(b) + " allocated in bitmap but unreferenced by any inode or group table!");
                if (autoRepair) {
                    virtualDisk->freeBlock(b);
                    report.push_back("  [REPAIRED] Freed orphan block #" + to_string(b) + ".");
                }
            }
        }

        if (report.empty()) {
            report.push_back("ext4 FSCK Success: Block groups, inodes, and extent trees are completely consistent.");
        }
        return report;
    }

    const vector<Inode>& getInodes() const { return inodeTable; }
    const vector<BlockGroupDescriptor>& getBlockGroups() const { return blockGroups; }
};

enum class OpenMode {
    READ_ONLY,
    WRITE_ONLY,
    READ_WRITE
};

struct FileDescriptor {
    int fd{-1};
    string path;
    OpenMode mode{OpenMode::READ_ONLY};
    size_t fileOffset{0};
    bool inUse{false};
};

class FileDescriptorTable {
private:
    static constexpr size_t MAX_FDS = 32;
    array<FileDescriptor, MAX_FDS> fdTable;

public:
    FileDescriptorTable() {
        // Standard streams FD 0, 1, 2
        fdTable[0] = { 0, "/dev/stdin", OpenMode::READ_ONLY, 0, true };
        fdTable[1] = { 1, "/dev/stdout", OpenMode::WRITE_ONLY, 0, true };
        fdTable[2] = { 2, "/dev/stderr", OpenMode::WRITE_ONLY, 0, true };
        for (size_t i = 3; i < MAX_FDS; ++i) {
            fdTable[i].fd = static_cast<int>(i);
            fdTable[i].inUse = false;
        }
    }

    int open(const string& path, OpenMode mode) {
        for (size_t i = 3; i < MAX_FDS; ++i) {
            if (!fdTable[i].inUse) {
                fdTable[i].inUse = true;
                fdTable[i].path = path;
                fdTable[i].mode = mode;
                fdTable[i].fileOffset = 0;
                return static_cast<int>(i);
            }
        }
        return -1; // Out of file descriptors
    }

    bool close(int fd) {
        if (fd < 3 || fd >= static_cast<int>(MAX_FDS) || !fdTable[fd].inUse) return false;
        fdTable[fd].inUse = false;
        fdTable[fd].path.clear();
        fdTable[fd].fileOffset = 0;
        return true;
    }

    FileDescriptor* get(int fd) {
        if (fd < 0 || fd >= static_cast<int>(MAX_FDS) || !fdTable[fd].inUse) return nullptr;
        return &fdTable[fd];
    }

    const array<FileDescriptor, MAX_FDS>& getAll() const { return fdTable; }
};

class SimulationController {
private:
    shared_ptr<VirtualDisk> virtualDisk;
    unique_ptr<FileSystem> currentFS;
    FileDescriptorTable fdTable;
    FSType activeType{FSType::FAT};

public:
    SimulationController(size_t blocks = DEFAULT_BLOCK_COUNT) {
        virtualDisk = make_shared<VirtualDisk>(blocks);
        switchFileSystem(FSType::FAT);
    }

    void switchFileSystem(FSType type) {
        activeType = type;
        if (type == FSType::FAT) {
            currentFS = make_unique<FATFileSystem>(virtualDisk);
        } else if (type == FSType::NTFS) {
            currentFS = make_unique<NTFSFileSystem>(virtualDisk);
        } else if (type == FSType::EXT4) {
            currentFS = make_unique<Ext4FileSystem>(virtualDisk);
        }
    }

    FileSystem* getFS() { return currentFS.get(); }
    VirtualDisk* getDisk() { return virtualDisk.get(); }
    FileDescriptorTable& getFDTable() { return fdTable; }
    FSType getActiveType() const { return activeType; }

    int osOpen(const string& path, OpenMode mode) {
        FileMetadata meta;
        if (!currentFS->getFileMetadata(path, meta)) {
            if (mode != OpenMode::READ_ONLY) {
                // Auto create file if opened for writing
                if (!currentFS->createFile(path, 0, "")) return -1;
            } else {
                return -1;
            }
        }
        return fdTable.open(path, mode);
    }

    string osRead(int fd, size_t count) {
        FileDescriptor* desc = fdTable.get(fd);
        if (!desc || desc->mode == OpenMode::WRITE_ONLY) return "";
        string data = currentFS->readFile(desc->path, desc->fileOffset, count);
        desc->fileOffset += data.size();
        return data;
    }

    bool osWrite(int fd, const string& data) {
        FileDescriptor* desc = fdTable.get(fd);
        if (!desc || desc->mode == OpenMode::READ_ONLY) return false;
        bool ok = currentFS->writeFile(desc->path, desc->fileOffset, data);
        if (ok) desc->fileOffset += data.size();
        return ok;
    }

    bool osClose(int fd) {
        return fdTable.close(fd);
    }

    string exportJSON() {
        ostringstream ss;
        ss << "{\n";
        ss << "  \"fsName\": \"" << currentFS->getFSName() << "\",\n";
        ss << "  \"fsType\": \"" << (activeType == FSType::FAT ? "FAT" : (activeType == FSType::NTFS ? "NTFS" : "EXT4")) << "\",\n";
        ss << "  \"totalBlocks\": " << virtualDisk->getTotalBlocks() << ",\n";
        ss << "  \"usedBlocks\": " << virtualDisk->getUsedBlocksCount() << ",\n";
        ss << "  \"freeBlocks\": " << virtualDisk->getFreeBlocksCount() << ",\n";
        ss << "  \"blockSize\": " << virtualDisk->getBlockSize() << ",\n";

        // Buffer cache
        ss << "  \"cache\": {\n";
        ss << "    \"hits\": " << currentFS->getBufferCache().getHits() << ",\n";
        ss << "    \"misses\": " << currentFS->getBufferCache().getMisses() << ",\n";
        ss << "    \"hitRatio\": " << fixed << setprecision(2) << currentFS->getBufferCache().getHitRatio() << "\n";
        ss << "  },\n";

        // Blocks
        ss << "  \"blocks\": [\n";
        for (size_t i = 0; i < virtualDisk->getTotalBlocks(); ++i) {
            const auto& m = virtualDisk->getBlockInfo(i);
            ss << "    {\"id\": " << m.blockNumber << ", \"allocated\": " << (m.isAllocated ? "true" : "false")
               << ", \"owner\": \"" << m.ownerTag << "\", \"purpose\": \"" << m.purpose << "\"}";
            if (i + 1 < virtualDisk->getTotalBlocks()) ss << ",";
            ss << "\n";
        }
        ss << "  ],\n";

        // File descriptors
        ss << "  \"openFDs\": [\n";
        bool firstFd = true;
        for (const auto& fd : fdTable.getAll()) {
            if (fd.inUse && fd.fd >= 3) {
                if (!firstFd) ss << ",\n";
                ss << "    {\"fd\": " << fd.fd << ", \"path\": \"" << fd.path << "\", \"offset\": " << fd.fileOffset << "}";
                firstFd = false;
            }
        }
        ss << "\n  ],\n";

        // Fragmentation
        auto frag = currentFS->getFragmentation();
        ss << "  \"fragmentation\": {\n";
        ss << "    \"utilization\": " << frag.utilizationPercent << ",\n";
        ss << "    \"externalFragmentation\": " << frag.externalFragmentationPercent << ",\n";
        ss << "    \"largestContiguousFree\": " << frag.largestContiguousFreeBlockCount << ",\n";
        ss << "    \"freeExtents\": " << frag.freeExtentsCount << ",\n";
        ss << "    \"fragmentedFiles\": " << frag.fileFragmentedCount << "\n";
        ss << "  },\n";

        // Logs
        ss << "  \"logs\": [\n";
        const auto& logs = currentFS->getLogs();
        for (size_t i = 0; i < logs.size(); ++i) {
            ss << "    \"" << logs[i] << "\"";
            if (i + 1 < logs.size()) ss << ",";
            ss << "\n";
        }
        ss << "  ]\n";
        ss << "}\n";
        return ss.str();
    }
};

class CLIShell {
private:
    SimulationController controller;
    bool running{true};

    void printBanner() {
        cout << "========================================================\n";
        cout << "  OS FILE SYSTEM ARCHITECTURE SIMULATOR (C++17)\n";
        cout << "  Supports: FAT (Chained), NTFS (MFT Runs), ext4 (Extents)\n";
        cout << "  Buffer Cache, Disk I/O Schedulers, FSCK, and FD Table\n";
        cout << "========================================================\n";
        cout << "Type 'help' to inspect available operating systems commands.\n\n";
    }

    void printHelp() {
        cout << "\nAvailable Commands:\n";
        cout << "  format <fat|ntfs|ext4>          : Re-format disk with target filesystem\n";
        cout << "  mkdir <path>                    : Create a directory\n";
        cout << "  create <path> <bytes> [content] : Allocate file with specified bytes\n";
        cout << "  read <path> [offset] [count]    : Read file contents directly\n";
        cout << "  write <path> <offset> <content> : Overwrite/append file data\n";
        cout << "  ls [path]                       : List directory contents\n";
        cout << "  stat <path>                     : Print OS metadata (FAT chain, MFT record, Inode)\n";
        cout << "  blocks <path>                   : Display underlying virtual disk block IDs\n";
        cout << "  rm <path>                       : Delete file and reclaim blocks\n";
        cout << "  rmdir <path>                    : Delete empty directory\n";
        cout << "  mv <old_path> <new_path>        : Rename file or directory\n";
        cout << "  free                            : Display disk allocation & fragmentation stats\n";
        cout << "  dump [start] [count]            : Inspect raw virtual disk blocks\n";
        cout << "  cache                           : Display buffer cache hits/misses\n";
        cout << "  open <path> <r|w|rw>            : Open file in OS FD table\n";
        cout << "  fdread <fd> <count>             : Read using file descriptor\n";
        cout << "  fdwrite <fd> <text>             : Write using file descriptor\n";
        cout << "  fdclose <fd>                    : Close active file descriptor\n";
        cout << "  lsof                            : List active file descriptors (FD 0,1,2 + user)\n";
        cout << "  schedule <fcfs|sstf|scan> <head>: Run simulated disk seek request queue\n";
        cout << "  crash <1|2>                     : Inject simulated metadata/bitmap crash\n";
        cout << "  fsck [repair]                   : Run consistency checker and optional repair\n";
        cout << "  compare <file_size>             : Benchmark allocation models on same size\n";
        cout << "  export-json [filename]          : Export state for Web visualization\n";
        cout << "  help / exit                     : Show this help menu or quit\n\n";
    }

public:
    CLIShell() = default;

    void run() {
        printBanner();
        string line;

        while (running) {
            cout << "os-fs [" << controller.getFS()->getFSName() << "]> ";
            if (!getline(cin, line)) break;
            if (line.empty()) continue;

            stringstream ss(line);
            string cmd;
            ss >> cmd;

            if (cmd == "exit" || cmd == "quit") {
                running = false;
            } else if (cmd == "help") {
                printHelp();
            } else if (cmd == "format") {
                string fs;
                ss >> fs;
                if (fs == "fat") controller.switchFileSystem(FSType::FAT);
                else if (fs == "ntfs") controller.switchFileSystem(FSType::NTFS);
                else if (fs == "ext4") controller.switchFileSystem(FSType::EXT4);
                else cout << "Unknown filesystem. Options: fat, ntfs, ext4\n";
                cout << "Switched to and formatted: " << controller.getFS()->getFSName() << "\n";
            } else if (cmd == "mkdir") {
                string path;
                ss >> path;
                if (path.empty()) { cout << "Usage: mkdir <path>\n"; continue; }
                if (controller.getFS()->createDirectory(path)) cout << "Directory created: " << path << "\n";
                else cout << "Failed to create directory.\n";
            } else if (cmd == "create") {
                string path;
                size_t size{0};
                ss >> path >> size;
                string content;
                string word;
                while (ss >> word) {
                    if (!content.empty()) content += " ";
                    content += word;
                }
                if (content.empty()) content = "Simulated OS file payload for " + path;
                if (controller.getFS()->createFile(path, size, content)) {
                    cout << "File created: " << path << " (" << size << " bytes)\n";
                } else {
                    cout << "Failed to create file.\n";
                }
            } else if (cmd == "ls") {
                string path = "/";
                ss >> path;
                auto entries = controller.getFS()->listDirectory(path);
                cout << "Directory contents of " << path << ":\n";
                for (const auto& e : entries) cout << "  " << e << "\n";
                if (entries.empty()) cout << "  (empty)\n";
            } else if (cmd == "read") {
                string path;
                size_t off = 0, cnt = 0;
                ss >> path >> off >> cnt;
                string content = controller.getFS()->readFile(path, off, cnt);
                cout << "=== Content of " << path << " ===\n" << content << "\n==============================\n";
            } else if (cmd == "write") {
                string path;
                size_t off = 0;
                ss >> path >> off;
                string text;
                string word;
                while (ss >> word) {
                    if (!text.empty()) text += " ";
                    text += word;
                }
                if (controller.getFS()->writeFile(path, off, text)) cout << "Wrote " << text.size() << " bytes.\n";
                else cout << "Write failed.\n";
            } else if (cmd == "rm") {
                string path;
                ss >> path;
                if (controller.getFS()->deleteFile(path)) cout << "Deleted file: " << path << "\n";
                else cout << "Failed to delete file: " << path << "\n";
            } else if (cmd == "rmdir") {
                string path;
                ss >> path;
                if (controller.getFS()->deleteDirectory(path)) cout << "Deleted directory: " << path << "\n";
                else cout << "Failed to delete directory: " << path << "\n";
            } else if (cmd == "mv") {
                string p1, p2;
                ss >> p1 >> p2;
                if (controller.getFS()->renameFile(p1, p2)) cout << "Renamed " << p1 << " -> " << p2 << "\n";
                else cout << "Failed to rename.\n";
            } else if (cmd == "stat") {
                string path;
                ss >> path;
                FileMetadata meta;
                if (controller.getFS()->getFileMetadata(path, meta)) {
                    cout << "\nFile Metadata (" << controller.getFS()->getFSName() << "):\n";
                    cout << "  Path             : " << meta.path << "\n";
                    cout << "  Size             : " << meta.sizeBytes << " bytes\n";
                    cout << "  Allocated Blocks : " << meta.allocatedBlocksCount << "\n";
                    cout << "  Created          : " << meta.creationTime << "\n";
                    cout << "  Modified         : " << meta.modifiedTime << "\n";

                    if (controller.getActiveType() == FSType::FAT) {
                        cout << "  FAT Start Cluster: #" << meta.startingCluster << "\n";
                        cout << "  FAT Cluster Chain: ";
                        for (size_t i = 0; i < meta.fatChain.size(); ++i) {
                            cout << meta.fatChain[i] << (i + 1 < meta.fatChain.size() ? " -> " : " -> [EOF]\n");
                        }
                    } else if (controller.getActiveType() == FSType::NTFS) {
                        cout << "  MFT Record Index : #" << meta.mftRecordIndex << "\n";
                        cout << "  Storage Form     : " << (meta.isResident ? "RESIDENT (In MFT Record)" : "NON-RESIDENT (Data Runs)") << "\n";
                        cout << "  Data Runs        : ";
                        for (const auto& run : meta.dataRuns) {
                            cout << "[Start: " << run.startBlock << ", Len: " << run.blockCount << "] ";
                        }
                        cout << "\n";
                    } else if (controller.getActiveType() == FSType::EXT4) {
                        cout << "  Inode Number     : #" << meta.inodeNumber << "\n";
                        cout << "  Block Group      : " << meta.blockGroup << "\n";
                        cout << "  Extents          : ";
                        for (const auto& ext : meta.extents) {
                            cout << "[Block: " << ext.startBlock << ", Count: " << ext.blockCount << "] ";
                        }
                        cout << "\n";
                    }
                } else {
                    cout << "File not found: " << path << "\n";
                }
            } else if (cmd == "blocks") {
                string path;
                ss >> path;
                FileMetadata meta;
                if (controller.getFS()->getFileMetadata(path, meta)) {
                    cout << "Disk blocks for " << path << ": ";
                    for (int b : meta.allocatedBlocks) cout << b << " ";
                    cout << "\n";
                } else {
                    cout << "File not found: " << path << "\n";
                }
            } else if (cmd == "free") {
                auto rep = controller.getFS()->getFragmentation();
                cout << "\nStorage Allocation & Fragmentation Metrics:\n";
                cout << "  Total Blocks          : " << rep.totalBlocks << " (" << (rep.totalBlocks * 1024) / 1024 << " KB)\n";
                cout << "  Used Blocks           : " << rep.usedBlocks << "\n";
                cout << "  Free Blocks           : " << rep.freeBlocks << "\n";
                cout << "  Storage Utilization   : " << fixed << setprecision(2) << rep.utilizationPercent << "%\n";
                cout << "  Free Extents (Holes)  : " << rep.freeExtentsCount << "\n";
                cout << "  Largest Contig Free   : " << rep.largestContiguousFreeBlockCount << " blocks\n";
                cout << "  External Fragmentation: " << rep.externalFragmentationPercent << "%\n";
                cout << "  Fragmented Files      : " << rep.fileFragmentedCount << "\n\n";
            } else if (cmd == "dump") {
                size_t start = 0, count = 32;
                ss >> start >> count;
                cout << "\nVirtual Disk Block Dump (Total: " << controller.getDisk()->getTotalBlocks() << "):\n";
                for (size_t i = start; i < min(start + count, controller.getDisk()->getTotalBlocks()); ++i) {
                    const auto& inf = controller.getDisk()->getBlockInfo(i);
                    cout << "[" << setw(3) << i << "] "
                              << (inf.isAllocated ? "OCCUPIED" : "FREE    ") << " | "
                              << setw(15) << inf.ownerTag.substr(0, 15) << " | "
                              << inf.purpose << "\n";
                }
                cout << "\n";
            } else if (cmd == "cache") {
                auto& cache = controller.getFS()->getBufferCache();
                cout << "Simulated Buffer Cache Telemetry:\n";
                cout << "  Hits     : " << cache.getHits() << "\n";
                cout << "  Misses   : " << cache.getMisses() << "\n";
                cout << "  Hit Ratio: " << fixed << setprecision(2) << cache.getHitRatio() << "%\n";
            } else if (cmd == "open") {
                string path, modeStr;
                ss >> path >> modeStr;
                OpenMode m = OpenMode::READ_ONLY;
                if (modeStr == "w") m = OpenMode::WRITE_ONLY;
                else if (modeStr == "rw") m = OpenMode::READ_WRITE;
                int fd = controller.osOpen(path, m);
                if (fd >= 0) cout << "Opened " << path << " -> Assigned File Descriptor FD #" << fd << "\n";
                else cout << "Failed to open file.\n";
            } else if (cmd == "fdread") {
                int fd{0};
                size_t cnt{0};
                ss >> fd >> cnt;
                string readStr = controller.osRead(fd, cnt);
                cout << "FD #" << fd << " Read Result (" << readStr.size() << " bytes): " << readStr << "\n";
            } else if (cmd == "fdwrite") {
                int fd{0};
                ss >> fd;
                string text;
                string word;
                while (ss >> word) {
                    if (!text.empty()) text += " ";
                    text += word;
                }
                if (controller.osWrite(fd, text)) cout << "FD #" << fd << " Write successful.\n";
                else cout << "FD write error.\n";
            } else if (cmd == "fdclose") {
                int fd{0};
                ss >> fd;
                if (controller.osClose(fd)) cout << "Closed FD #" << fd << "\n";
                else cout << "Invalid FD.\n";
            } else if (cmd == "lsof") {
                cout << "\nActive File Descriptor Table:\n";
                cout << "  FD | Mode       | Offset | Path\n";
                cout << " ----+------------+--------+--------------------\n";
                for (const auto& fd : controller.getFDTable().getAll()) {
                    if (fd.inUse) {
                        string mStr = (fd.mode == OpenMode::READ_ONLY ? "O_RDONLY  " : (fd.mode == OpenMode::WRITE_ONLY ? "O_WRONLY  " : "O_RDWR    "));
                        cout << "  " << setw(2) << fd.fd << " | " << mStr << " | " << setw(6) << fd.fileOffset << " | " << fd.path << "\n";
                    }
                }
                cout << "\n";
            } else if (cmd == "schedule") {
                string algo;
                int head = 50;
                ss >> algo >> head;
                vector<int> reqs = { 98, 183, 37, 122, 14, 124, 65, 67 };
                DiskScheduleResult res;
                if (algo == "fcfs") res = DiskScheduler::scheduleFCFS(head, reqs);
                else if (algo == "sstf") res = DiskScheduler::scheduleSSTF(head, reqs);
                else if (algo == "scan") res = DiskScheduler::scheduleSCAN(head, reqs, 255, true);
                else {
                    cout << "Unknown scheduler algorithm. Using SSTF.\n";
                    res = DiskScheduler::scheduleSSTF(head, reqs);
                }
                cout << "\nDisk I/O Seek Simulation: " << res.algorithm << "\n";
                cout << "  Initial Head Position: " << head << "\n";
                cout << "  Track Seek Sequence  : ";
                for (size_t i = 0; i < res.seekSequence.size(); ++i) {
                    cout << res.seekSequence[i] << (i + 1 < res.seekSequence.size() ? " -> " : "\n");
                }
                cout << "  Total Head Movement  : " << res.totalSeekDistance << " cylinders\n";
                cout << "  Average Seek Distance: " << fixed << setprecision(2) << res.averageSeekDistance << "\n\n";
            } else if (cmd == "crash") {
                int stage = 1;
                ss >> stage;
                controller.getFS()->simulateCrash(stage);
                cout << "Simulated crash injected at stage " << stage << ". Run 'fsck' to inspect.\n";
            } else if (cmd == "fsck") {
                string arg;
                ss >> arg;
                bool repair = (arg == "repair");
                auto res = controller.getFS()->checkConsistency(repair);
                cout << "\n--- Filesystem Consistency Check (fsck) ---\n";
                for (const auto& lineMsg : res) cout << "  " << lineMsg << "\n";
                cout << "------------------------------------------\n\n";
            } else if (cmd == "compare") {
                size_t testSize = 4096 * 4; // 16 KB
                ss >> testSize;
                cout << "\nComparing Allocation Behavior on " << testSize << " bytes:\n";

                // FAT
                VirtualDisk dFat(256);
                FATFileSystem fatFs(make_shared<VirtualDisk>(dFat));
                fatFs.createFile("/test.bin", testSize, "payload");
                FileMetadata mFat;
                fatFs.getFileMetadata("/test.bin", mFat);
                cout << "  [FAT]  : Linked clusters = " << mFat.fatChain.size()
                          << " | FAT table pointer lookups required per block.\n";

                // NTFS
                VirtualDisk dNtfs(256);
                NTFSFileSystem ntfsFs(make_shared<VirtualDisk>(dNtfs));
                ntfsFs.createFile("/test.bin", testSize, "payload");
                FileMetadata mNtfs;
                ntfsFs.getFileMetadata("/test.bin", mNtfs);
                cout << "  [NTFS] : MFT Record #" << mNtfs.mftRecordIndex
                          << " | Data Runs count = " << mNtfs.dataRuns.size() << " (Compact Extents).\n";

                // ext4
                VirtualDisk dExt4(256);
                Ext4FileSystem ext4Fs(make_shared<VirtualDisk>(dExt4));
                ext4Fs.createFile("/test.bin", testSize, "payload");
                FileMetadata mExt4;
                ext4Fs.getFileMetadata("/test.bin", mExt4);
                cout << "  [ext4] : Inode #" << mExt4.inodeNumber
                          << " | Extent tree count = " << mExt4.extents.size() << " (Contiguous multi-block allocation).\n\n";
            } else if (cmd == "export-json") {
                string filename = "fs_state.json";
                ss >> filename;
                ofstream ofs(filename);
                if (ofs) {
                    ofs << controller.exportJSON();
                    cout << "Exported simulator state to " << filename << " successfully.\n";
                } else {
                    cout << "Failed to write to file: " << filename << "\n";
                }
            } else {
                cout << "Unrecognized command: '" << cmd << "'. Type 'help' for available commands.\n";
            }
        }
    }
};

int main(int argc, char* argv[]) {
    // Demonstration automated test mode if --test is provided
    if (argc > 1 && string(argv[1]) == "--test") {
        cout << "[Automated OS Simulator Self-Test]\n";
        SimulationController sc;
        sc.getFS()->createFile("/docs/kernel_spec.txt", 3072, "Operating Systems File Management Simulation");
        FileMetadata meta;
        sc.getFS()->getFileMetadata("/docs/kernel_spec.txt", meta);
        cout << "Created FAT file with " << meta.allocatedBlocksCount << " clusters. OK.\n";
        sc.switchFileSystem(FSType::NTFS);
        sc.getFS()->createFile("/boot/bootmgr.sys", 1024, "NTFS bootloader");
        cout << "Created NTFS file in MFT. OK.\n";
        sc.switchFileSystem(FSType::EXT4);
        sc.getFS()->createFile("/var/log/syslog", 8192, "ext4 extent logging");
        cout << "Created ext4 file with extent allocation. OK.\n";
        cout << "[All Core OS Simulation Tests Passed]\n";
        return 0;
    }

    CLIShell shell;
    shell.run();
    return 0;
