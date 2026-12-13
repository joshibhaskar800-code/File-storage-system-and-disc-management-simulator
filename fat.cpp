using namespace std;

#include <iostream>
/*
===============================================================
FAT FILE SYSTEM
Main class:
- FATFileSystem

Key concepts:
- FAT table
- cluster chains
- file and directory operations
- fragmentation
- crash simulation
- consistency checking / FSCK-style validation

Dashboard mapping:
- FAT-16 Chained selector
- Starting Cluster
- Cluster Chain
- FAT table visualization
===============================================================
This file is a responsibility extract from the original single-file
C++ simulator. It is intended for contribution/presentation tracking.
The complete compilable source is also included in the ZIP as
Original_Full_Project.cpp.
===============================================================
*/

class FATFileSystem : public FileSystem {
private:
    size_t reservedBlocksCount{4}; // Boot Sector & FAT table
    vector<uint16_t> fatTable;
    map<string, FileMetadata> directoryTable;

public:
    FATFileSystem(shared_ptr<VirtualDisk> disk) : FileSystem(disk) {
        format();
    }

    FSType getFSType() const override { return FSType::FAT; }
    string getFSName() const override { return "FAT (File Allocation Table)"; }

    bool format() override {
        virtualDisk->formatDisk();
        bufferCache.clear();
        size_t total = virtualDisk->getTotalBlocks();
        fatTable.assign(total, FAT_ENTRY_FREE);
        directoryTable.clear();

        // Mark reserved blocks in FAT
        for (size_t i = 0; i < reservedBlocksCount; ++i) {
            fatTable[i] = FAT_ENTRY_RESERVED;
            virtualDisk->allocateSpecificBlock(i, "SYSTEM", i == 0 ? "FAT_BootSector" : "FAT_TableBlock");
        }

        // Create root directory
        FileMetadata root;
        root.path = "/";
        root.name = "/";
        root.type = FileType::DIRECTORY;
        root.sizeBytes = 0;
        root.creationTime = getTimestamp();
        root.modifiedTime = root.creationTime;
        directoryTable["/"] = root;

        log("Formatted disk with FAT-16 style architecture. Total Clusters: " + to_string(total));
        return true;
    }

    bool createFile(const string& path, size_t sizeBytes, const string& content = "") override {
        if (directoryTable.find(path) != directoryTable.end()) {
            log("Error: File already exists at " + path);
            return false;
        }

        size_t bSize = virtualDisk->getBlockSize();
        size_t neededBlocks = (sizeBytes == 0) ? 1 : (sizeBytes + bSize - 1) / bSize;

        vector<size_t> allocated;
        for (size_t i = reservedBlocksCount; i < fatTable.size(); ++i) {
            if (fatTable[i] == FAT_ENTRY_FREE && virtualDisk->isFree(i)) {
                allocated.push_back(i);
                if (allocated.size() == neededBlocks) break;
            }
        }

        if (allocated.size() < neededBlocks) {
            log("Error: Not enough contiguous/free space for " + path + " (Needed: " + to_string(neededBlocks) + ")");
            return false;
        }

        // Link FAT cluster chain
        for (size_t idx = 0; idx < allocated.size(); ++idx) {
            size_t curr = allocated[idx];
            virtualDisk->allocateSpecificBlock(curr, path, "FAT_Cluster");
            if (idx + 1 < allocated.size()) {
                fatTable[curr] = static_cast<uint16_t>(allocated[idx + 1]);
            } else {
                fatTable[curr] = FAT_ENTRY_EOF;
            }
        }

        // Write content into clusters
        vector<uint8_t> blockBuf(bSize, 0);
        size_t writtenBytes = 0;
        for (size_t idx = 0; idx < allocated.size(); ++idx) {
            blockBuf.assign(bSize, 0);
            if (writtenBytes < content.size()) {
                size_t chunk = min(bSize, content.size() - writtenBytes);
                memcpy(blockBuf.data(), content.data() + writtenBytes, chunk);
                writtenBytes += chunk;
            }
            virtualDisk->writeBlock(allocated[idx], blockBuf, path, "ClusterData");
            bufferCache.put(allocated[idx], blockBuf);
        }

        // Register in directory table
        FileMetadata meta;
        meta.path = path;
        meta.name = path.substr(path.find_last_of('/') + 1);
        meta.type = FileType::REGULAR_FILE;
        meta.sizeBytes = sizeBytes;
        meta.allocatedBlocksCount = allocated.size();
        meta.startingCluster = static_cast<uint16_t>(allocated[0]);
        for (auto blk : allocated) {
            meta.allocatedBlocks.push_back(static_cast<int>(blk));
            meta.fatChain.push_back(static_cast<uint16_t>(blk));
        }
        meta.creationTime = getTimestamp();
        meta.modifiedTime = meta.creationTime;

        directoryTable[path] = meta;
        log("Created file " + path + " with FAT Chain start cluster #" + to_string(meta.startingCluster));
        return true;
    }

    bool deleteFile(const string& path) override {
        auto it = directoryTable.find(path);
        if (it == directoryTable.end() || it->second.type == FileType::DIRECTORY) {
            log("Error: File not found or is a directory: " + path);
            return false;
        }

        uint16_t curr = it->second.startingCluster;
        while (curr != FAT_ENTRY_EOF && curr != FAT_ENTRY_FREE && curr < fatTable.size()) {
            uint16_t nextCluster = fatTable[curr];
            fatTable[curr] = FAT_ENTRY_FREE;
            virtualDisk->freeBlock(curr);
            bufferCache.invalidate(curr);
            if (nextCluster >= FAT_ENTRY_RESERVED) break;
            curr = nextCluster;
        }

        directoryTable.erase(it);
        log("Deleted file " + path + " and returned cluster chain to free pool.");
        return true;
    }

    string readFile(const string& path, size_t offset = 0, size_t count = 0) override {
        auto it = directoryTable.find(path);
        if (it == directoryTable.end()) return "";

        const auto& meta = it->second;
        if (count == 0 || offset + count > meta.sizeBytes) {
            count = (meta.sizeBytes > offset) ? meta.sizeBytes - offset : 0;
        }

        string result;
        size_t bSize = virtualDisk->getBlockSize();
        size_t currOffset = 0;

        uint16_t curr = meta.startingCluster;
        while (curr != FAT_ENTRY_EOF && curr < fatTable.size() && result.size() < count) {
            vector<uint8_t> blockData;
            if (!bufferCache.get(curr, blockData)) {
                virtualDisk->readBlock(curr, blockData);
                bufferCache.put(curr, blockData);
            }

            for (size_t i = 0; i < bSize && currOffset < meta.sizeBytes && result.size() < count; ++i) {
                if (currOffset >= offset) {
                    result.push_back(static_cast<char>(blockData[i]));
                }
                currOffset++;
            }
            curr = fatTable[curr];
            if (curr >= FAT_ENTRY_RESERVED) break;
        }
        log("Read " + to_string(result.size()) + " bytes from " + path);
        return result;
    }

    bool writeFile(const string& path, size_t offset, const string& data) override {
        auto it = directoryTable.find(path);
        if (it == directoryTable.end()) return false;
        string existing = readFile(path);
        if (offset + data.size() > existing.size()) {
            existing.resize(offset + data.size(), '\0');
        }
        memcpy(&existing[offset], data.data(), data.size());
        deleteFile(path);
        return createFile(path, existing.size(), existing);
    }

    bool renameFile(const string& oldPath, const string& newPath) override {
        auto it = directoryTable.find(oldPath);
        if (it == directoryTable.end()) return false;
        FileMetadata meta = it->second;
        meta.path = newPath;
        meta.name = newPath.substr(newPath.find_last_of('/') + 1);
        meta.modifiedTime = getTimestamp();
        directoryTable.erase(it);
        directoryTable[newPath] = meta;
        log("Renamed " + oldPath + " to " + newPath);
        return true;
    }

    bool createDirectory(const string& path) override {
        if (directoryTable.find(path) != directoryTable.end()) return false;
        FileMetadata dir;
        dir.path = path;
        dir.name = path.substr(path.find_last_of('/') + 1);
        dir.type = FileType::DIRECTORY;
        dir.creationTime = getTimestamp();
        dir.modifiedTime = dir.creationTime;
        directoryTable[path] = dir;
        log("Created directory: " + path);
        return true;
    }

    bool deleteDirectory(const string& path) override {
        auto it = directoryTable.find(path);
        if (it == directoryTable.end() || it->second.type != FileType::DIRECTORY) return false;
        for (const auto& pair : directoryTable) {
            if (pair.first != path && pair.first.rfind(path, 0) == 0) {
                log("Error: Directory not empty: " + path);
                return false;
            }
        }
        directoryTable.erase(it);
        log("Deleted directory: " + path);
        return true;
    }

    vector<string> listDirectory(const string& path) override {
        vector<string> entries;
        string prefix = (path == "/") ? "/" : path + "/";
        for (const auto& pair : directoryTable) {
            if (pair.first == path) continue;
            if (pair.first.rfind(prefix, 0) == 0) {
                string rel = pair.first.substr(prefix.size());
                if (rel.find('/') == string::npos) {
                    entries.push_back((pair.second.type == FileType::DIRECTORY ? "[DIR]  " : "[FILE] ") + rel);
                }
            }
        }
        return entries;
    }

    bool getFileMetadata(const string& path, FileMetadata& outMeta) override {
        auto it = directoryTable.find(path);
        if (it == directoryTable.end()) return false;
        outMeta = it->second;
        // Refresh FAT chain from table
        outMeta.fatChain.clear();
        outMeta.allocatedBlocks.clear();
        if (outMeta.type == FileType::REGULAR_FILE) {
            uint16_t curr = outMeta.startingCluster;
            while (curr != FAT_ENTRY_EOF && curr != FAT_ENTRY_FREE && curr < fatTable.size()) {
                outMeta.fatChain.push_back(curr);
                outMeta.allocatedBlocks.push_back(static_cast<int>(curr));
                if (fatTable[curr] >= FAT_ENTRY_RESERVED) break;
                curr = fatTable[curr];
            }
        }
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

        // Count fragmented files
        for (const auto& pair : directoryTable) {
            if (pair.second.type == FileType::REGULAR_FILE && pair.second.fatChain.size() > 1) {
                bool frag = false;
                for (size_t i = 1; i < pair.second.fatChain.size(); ++i) {
                    if (pair.second.fatChain[i] != pair.second.fatChain[i - 1] + 1) {
                        frag = true;
                        break;
                    }
                }
                if (frag) rep.fileFragmentedCount++;
            }
        }
        return rep;
    }

    void simulateCrash(int stage) override {
        if (stage == 1) {
            // Orphan cluster crash: mark clusters allocated in FAT table but not in any directory
            fatTable[40] = 41;
            fatTable[41] = FAT_ENTRY_EOF;
            virtualDisk->allocateSpecificBlock(40, "ORPHAN_DATA", "Simulated_Crash_Stage1");
            virtualDisk->allocateSpecificBlock(41, "ORPHAN_DATA", "Simulated_Crash_Stage1");
            log("[CRASH SIMULATED] Injected orphan FAT chain at clusters 40->41 without directory reference.");
        } else if (stage == 2) {
            // Broken chain crash: directory points to cluster 80, but FAT marks it free
            FileMetadata ghost;
            ghost.path = "/corrupt_fat.bin";
            ghost.name = "corrupt_fat.bin";
            ghost.type = FileType::REGULAR_FILE;
            ghost.sizeBytes = 2048;
            ghost.startingCluster = 80;
            directoryTable["/corrupt_fat.bin"] = ghost;
            fatTable[80] = FAT_ENTRY_FREE;
            log("[CRASH SIMULATED] Injected missing cluster reference at cluster 80.");
        }
    }

    vector<string> checkConsistency(bool autoRepair) override {
        vector<string> report;
        set<uint16_t> referencedClusters;

        // Collect all clusters referenced by directory
        for (auto& pair : directoryTable) {
            if (pair.second.type != FileType::REGULAR_FILE) continue;
            uint16_t curr = pair.second.startingCluster;
            while (curr != FAT_ENTRY_EOF && curr != FAT_ENTRY_FREE && curr < fatTable.size()) {
                if (fatTable[curr] == FAT_ENTRY_FREE) {
                    report.push_back("Inconsistency: File " + pair.first + " references cluster #" + to_string(curr) + " marked FREE in FAT!");
                    if (autoRepair) {
                        fatTable[curr] = FAT_ENTRY_EOF;
                        virtualDisk->allocateSpecificBlock(curr, pair.first, "RecoveredByFSCK");
                        report.push_back("  [REPAIRED] Allocated cluster #" + to_string(curr) + " in FAT.");
                    }
                }
                referencedClusters.insert(curr);
                if (fatTable[curr] >= FAT_ENTRY_RESERVED) break;
                curr = fatTable[curr];
            }
        }

        // Check for orphan clusters in FAT
        for (size_t i = reservedBlocksCount; i < fatTable.size(); ++i) {
            if (fatTable[i] != FAT_ENTRY_FREE && referencedClusters.find(static_cast<uint16_t>(i)) == referencedClusters.end()) {
                report.push_back("Inconsistency: Orphan cluster #" + to_string(i) + " allocated in FAT but unreferenced by any directory!");
                if (autoRepair) {
                    fatTable[i] = FAT_ENTRY_FREE;
                    virtualDisk->freeBlock(i);
                    report.push_back("  [REPAIRED] Reclaimed orphan cluster #" + to_string(i) + " to free pool.");
                }
            }
        }

        if (report.empty()) {
            report.push_back("FSCK Success: File system is 100% consistent. No errors detected.");
        }
        return report;
    }

    const vector<uint16_t>& getRawFatTable() const { return fatTable; }
};

