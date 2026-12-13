using namespace std;

#include <iostream>
/*
===============================================================
NTFS
Main components:
- MFTRecord
- NTFSFileSystem

Key concepts:
- Master File Table (MFT)
- resident data
- non-resident data
- data runs
- file/directory operations
- fragmentation
- crash and consistency checking

Dashboard mapping:
- NTFS (MFT Runs)
- MFT Record Index
- RESIDENT / NON-RESIDENT display
- Data Runs visualization
===============================================================
This file is a responsibility extract from the original single-file
C++ simulator. It is intended for contribution/presentation tracking.
The complete compilable source is also included in the ZIP as
Original_Full_Project.cpp.
===============================================================
*/

struct MFTRecord {
    int recordNumber{-1};
    bool inUse{false};
    string fileName;
    FileType type{FileType::REGULAR_FILE};
    size_t fileSize{0};
    bool isResident{true};
    string residentData;
    vector<Extent> dataRuns; // Non-resident extents: (startBlock, length)
    string creationTime;
    string modifiedTime;
    uint32_t attributesFlag{0x0020}; // Archive attribute
};

class NTFSFileSystem : public FileSystem {
private:
    size_t mftReservedBlocks{8}; // Records 0 to 7 reserved for $MFT, $LogFile, $Bitmap, etc.
    vector<MFTRecord> mft;
    map<string, int> pathToMftIndex;
    static constexpr size_t MAX_RESIDENT_SIZE = 256;

public:
    NTFSFileSystem(shared_ptr<VirtualDisk> disk) : FileSystem(disk) {
        format();
    }

    FSType getFSType() const override { return FSType::NTFS; }
    string getFSName() const override { return "NTFS (New Technology File System)"; }

    bool format() override {
        virtualDisk->formatDisk();
        bufferCache.clear();
        mft.clear();
        pathToMftIndex.clear();
        mft.resize(64);

        // System MFT records
        for (int i = 0; i < 8; ++i) {
            mft[i].recordNumber = i;
            mft[i].inUse = true;
            mft[i].isResident = true;
            mft[i].creationTime = getTimestamp();
            mft[i].modifiedTime = mft[i].creationTime;
            virtualDisk->allocateSpecificBlock(i, "$SYSTEM", "MFT_SystemRecord_" + to_string(i));
        }

        mft[0].fileName = "$MFT";
        mft[1].fileName = "$MFTMirr";
        mft[2].fileName = "$LogFile";
        mft[3].fileName = "$Volume";
        mft[5].fileName = "."; // Root
        mft[5].type = FileType::DIRECTORY;
        mft[6].fileName = "$Bitmap";
        mft[7].fileName = "$Boot";

        pathToMftIndex["/"] = 5;
        log("Formatted disk with NTFS educational model. Initialized $MFT and $Bitmap.");
        return true;
    }

    bool createFile(const string& path, size_t sizeBytes, const string& content = "") override {
        if (pathToMftIndex.find(path) != pathToMftIndex.end()) {
            log("Error: File already exists: " + path);
            return false;
        }

        // Find free MFT record
        int mftIdx = -1;
        for (size_t i = 8; i < mft.size(); ++i) {
            if (!mft[i].inUse) {
                mftIdx = static_cast<int>(i);
                break;
            }
        }
        if (mftIdx == -1) {
            log("Error: MFT table exhausted.");
            return false;
        }

        MFTRecord rec;
        rec.recordNumber = mftIdx;
        rec.inUse = true;
        rec.fileName = path.substr(path.find_last_of('/') + 1);
        rec.fileSize = sizeBytes;
        rec.creationTime = getTimestamp();
        rec.modifiedTime = rec.creationTime;

        if (sizeBytes <= MAX_RESIDENT_SIZE) {
            // Resident attribute storage
            rec.isResident = true;
            rec.residentData = content;
            if (rec.residentData.size() < sizeBytes) rec.residentData.resize(sizeBytes, '\0');
            log("File " + path + " stored as RESIDENT in MFT Record #" + to_string(mftIdx));
        } else {
            // Non-resident storage: allocate extents (data runs)
            rec.isResident = false;
            size_t bSize = virtualDisk->getBlockSize();
            size_t neededBlocks = (sizeBytes + bSize - 1) / bSize;

            size_t allocated = 0;
            size_t currSearch = mftReservedBlocks;
            while (allocated < neededBlocks && currSearch < virtualDisk->getTotalBlocks()) {
                // Find contiguous run
                if (virtualDisk->isFree(currSearch)) {
                    uint32_t runStart = static_cast<uint32_t>(currSearch);
                    uint32_t runLen = 0;
                    while (currSearch < virtualDisk->getTotalBlocks() && virtualDisk->isFree(currSearch) && allocated < neededBlocks) {
                        virtualDisk->allocateSpecificBlock(currSearch, path, "NTFS_DataRun");
                        runLen++;
                        allocated++;
                        currSearch++;
                    }
                    rec.dataRuns.push_back({ runStart, runLen });
                } else {
                    currSearch++;
                }
            }

            if (allocated < neededBlocks) {
                // Rollback
                for (const auto& run : rec.dataRuns) {
                    for (size_t b = 0; b < run.blockCount; ++b) virtualDisk->freeBlock(run.startBlock + b);
                }
                log("Error: Insufficient space for non-resident allocation of " + path);
                return false;
            }

            // Write content
            size_t written = 0;
            for (const auto& run : rec.dataRuns) {
                for (size_t b = 0; b < run.blockCount; ++b) {
                    vector<uint8_t> blockBuf(bSize, 0);
                    if (written < content.size()) {
                        size_t chunk = min(bSize, content.size() - written);
                        memcpy(blockBuf.data(), content.data() + written, chunk);
                        written += chunk;
                    }
                    virtualDisk->writeBlock(run.startBlock + b, blockBuf, path, "NTFS_DataBlock");
                    bufferCache.put(run.startBlock + b, blockBuf);
                }
            }
            log("File " + path + " allocated as NON-RESIDENT across " + to_string(rec.dataRuns.size()) + " data run(s).");
        }

        mft[mftIdx] = rec;
        pathToMftIndex[path] = mftIdx;
        return true;
    }

    bool deleteFile(const string& path) override {
        auto it = pathToMftIndex.find(path);
        if (it == pathToMftIndex.end()) return false;
        int idx = it->second;
        auto& rec = mft[idx];

        if (!rec.isResident) {
            for (const auto& run : rec.dataRuns) {
                for (size_t b = 0; b < run.blockCount; ++b) {
                    virtualDisk->freeBlock(run.startBlock + b);
                    bufferCache.invalidate(run.startBlock + b);
                }
            }
        }

        rec.inUse = false;
        rec.dataRuns.clear();
        rec.residentData.clear();
        pathToMftIndex.erase(it);
        log("Deleted " + path + " and marked MFT Record #" + to_string(idx) + " as unused.");
        return true;
    }

    string readFile(const string& path, size_t offset = 0, size_t count = 0) override {
        auto it = pathToMftIndex.find(path);
        if (it == pathToMftIndex.end()) return "";
        const auto& rec = mft[it->second];

        if (count == 0 || offset + count > rec.fileSize) {
            count = (rec.fileSize > offset) ? rec.fileSize - offset : 0;
        }

        if (rec.isResident) {
            if (offset >= rec.residentData.size()) return "";
            return rec.residentData.substr(offset, count);
        }

        string result;
        size_t bSize = virtualDisk->getBlockSize();
        size_t currentByteOffset = 0;

        for (const auto& run : rec.dataRuns) {
            for (size_t b = 0; b < run.blockCount && result.size() < count; ++b) {
                size_t blk = run.startBlock + b;
                vector<uint8_t> blockBuf;
                if (!bufferCache.get(blk, blockBuf)) {
                    virtualDisk->readBlock(blk, blockBuf);
                    bufferCache.put(blk, blockBuf);
                }

                for (size_t i = 0; i < bSize && currentByteOffset < rec.fileSize && result.size() < count; ++i) {
                    if (currentByteOffset >= offset) {
                        result.push_back(static_cast<char>(blockBuf[i]));
                    }
                    currentByteOffset++;
                }
            }
        }
        return result;
    }

    bool writeFile(const string& path, size_t offset, const string& data) override {
        auto it = pathToMftIndex.find(path);
        if (it == pathToMftIndex.end()) return false;
        string existing = readFile(path);
        if (offset + data.size() > existing.size()) {
            existing.resize(offset + data.size(), '\0');
        }
        memcpy(&existing[offset], data.data(), data.size());
        deleteFile(path);
        return createFile(path, existing.size(), existing);
    }

    bool renameFile(const string& oldPath, const string& newPath) override {
        auto it = pathToMftIndex.find(oldPath);
        if (it == pathToMftIndex.end()) return false;
        int idx = it->second;
        mft[idx].fileName = newPath.substr(newPath.find_last_of('/') + 1);
        mft[idx].modifiedTime = getTimestamp();
        pathToMftIndex.erase(it);
        pathToMftIndex[newPath] = idx;
        log("Renamed NTFS file from " + oldPath + " to " + newPath);
        return true;
    }

    bool createDirectory(const string& path) override {
        if (pathToMftIndex.find(path) != pathToMftIndex.end()) return false;
        int mftIdx = -1;
        for (size_t i = 8; i < mft.size(); ++i) {
            if (!mft[i].inUse) { mftIdx = static_cast<int>(i); break; }
        }
        if (mftIdx == -1) return false;

        MFTRecord rec;
        rec.recordNumber = mftIdx;
        rec.inUse = true;
        rec.fileName = path.substr(path.find_last_of('/') + 1);
        rec.type = FileType::DIRECTORY;
        rec.isResident = true;
        rec.creationTime = getTimestamp();
        rec.modifiedTime = rec.creationTime;

        mft[mftIdx] = rec;
        pathToMftIndex[path] = mftIdx;
        log("Created NTFS directory MFT Record #" + to_string(mftIdx) + ": " + path);
        return true;
    }

    bool deleteDirectory(const string& path) override {
        auto it = pathToMftIndex.find(path);
        if (it == pathToMftIndex.end() || mft[it->second].type != FileType::DIRECTORY) return false;
        for (const auto& pair : pathToMftIndex) {
            if (pair.first != path && pair.first.rfind(path, 0) == 0) return false;
        }
        mft[it->second].inUse = false;
        pathToMftIndex.erase(it);
        return true;
    }

    vector<string> listDirectory(const string& path) override {
        vector<string> entries;
        string prefix = (path == "/") ? "/" : path + "/";
        for (const auto& pair : pathToMftIndex) {
            if (pair.first == path) continue;
            if (pair.first.rfind(prefix, 0) == 0) {
                string rel = pair.first.substr(prefix.size());
                if (rel.find('/') == string::npos) {
                    const auto& rec = mft[pair.second];
                    entries.push_back((rec.type == FileType::DIRECTORY ? "[DIR]  " : "[MFT]  ") + rel);
                }
            }
        }
        return entries;
    }

    bool getFileMetadata(const string& path, FileMetadata& outMeta) override {
        auto it = pathToMftIndex.find(path);
        if (it == pathToMftIndex.end()) return false;
        const auto& rec = mft[it->second];

        outMeta.path = path;
        outMeta.name = rec.fileName;
        outMeta.type = rec.type;
        outMeta.sizeBytes = rec.fileSize;
        outMeta.mftRecordIndex = rec.recordNumber;
        outMeta.isResident = rec.isResident;
        outMeta.dataRuns = rec.dataRuns;
        outMeta.creationTime = rec.creationTime;
        outMeta.modifiedTime = rec.modifiedTime;

        outMeta.allocatedBlocks.clear();
        for (const auto& run : rec.dataRuns) {
            for (size_t b = 0; b < run.blockCount; ++b) {
                outMeta.allocatedBlocks.push_back(static_cast<int>(run.startBlock + b));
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

        for (const auto& rec : mft) {
            if (rec.inUse && !rec.isResident && rec.dataRuns.size() > 1) {
                rep.fileFragmentedCount++;
            }
        }
        return rep;
    }

    void simulateCrash(int stage) override {
        if (stage == 1) {
            // Torn write: Allocate blocks in VirtualDisk without saving data runs to MFT record
            int blk = virtualDisk->allocateBlock("ORPHAN_NTFS", "CrashTornWrite");
            if (blk != -1) {
                virtualDisk->allocateBlock("ORPHAN_NTFS", "CrashTornWrite");
                log("[CRASH SIMULATED] VirtualDisk blocks allocated without MFT record registration.");
            }
        } else if (stage == 2) {
            // Inconsistent MFT: MFT marks blocks allocated that are flagged free in bitmap
            MFTRecord phantom;
            phantom.recordNumber = 45;
            phantom.inUse = true;
            phantom.fileName = "phantom_record.sys";
            phantom.fileSize = 4096;
            phantom.isResident = false;
            phantom.dataRuns.push_back({ 75, 4 });
            mft[45] = phantom;
            pathToMftIndex["/phantom_record.sys"] = 45;
            // Ensure blocks 75-78 are free in virtual disk
            for (int b = 75; b < 79; ++b) virtualDisk->freeBlock(b);
            log("[CRASH SIMULATED] MFT Record #45 points to blocks 75-78 that are FREE in VirtualDisk bitmap.");
        }
    }

    vector<string> checkConsistency(bool autoRepair) override {
        vector<string> report;
        set<int> mftClaimedBlocks;

        // System blocks
        for (int i = 0; i < 8; ++i) mftClaimedBlocks.insert(i);

        for (const auto& rec : mft) {
            if (!rec.inUse || rec.isResident) continue;
            for (const auto& run : rec.dataRuns) {
                for (size_t b = 0; b < run.blockCount; ++b) {
                    int blk = static_cast<int>(run.startBlock + b);
                    if (virtualDisk->isFree(blk)) {
                        report.push_back("Inconsistency: MFT #" + to_string(rec.recordNumber) + " (" + rec.fileName +
                                         ") references block #" + to_string(blk) + " which is marked FREE in disk bitmap!");
                        if (autoRepair) {
                            virtualDisk->allocateSpecificBlock(blk, rec.fileName, "Repaired_MFT_Ref");
                            report.push_back("  [REPAIRED] Allocated block #" + to_string(blk) + " in disk bitmap.");
                        }
                    }
                    mftClaimedBlocks.insert(blk);
                }
            }
        }

        // Check for orphan blocks
        for (size_t b = 0; b < virtualDisk->getTotalBlocks(); ++b) {
            if (!virtualDisk->isFree(b) && mftClaimedBlocks.find(static_cast<int>(b)) == mftClaimedBlocks.end()) {
                report.push_back("Inconsistency: Disk block #" + to_string(b) + " allocated in disk bitmap but unreferenced by any MFT record!");
                if (autoRepair) {
                    virtualDisk->freeBlock(b);
                    report.push_back("  [REPAIRED] Deallocated unreferenced block #" + to_string(b) + ".");
                }
            }
        }

        if (report.empty()) {
            report.push_back("NTFS FSCK Success: Master File Table and Block Bitmaps are synchronized.");
        }
        return report;
    }

    const vector<MFTRecord>& getMFTRecords() const { return mft; }
};

