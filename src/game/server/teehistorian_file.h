#ifndef GAME_SERVER_TEEHISTORIAN_FILE_H
#define GAME_SERVER_TEEHISTORIAN_FILE_H

#include <base/types.h>

#include <cstdint>

class IStorage;

/**
 * Writes one teehistorian recording, optionally split into several files.
 *
 * Splitting happens at arbitrary byte offsets. Only the first file has a
 * header. Concatenating all files in order gives the complete recording.
 */
class CTeeHistorianFile
{
public:
	bool Open(IStorage *pStorage, const char *pFilename);
	void Write(const void *pData, int DataSize);
	/**
	 * Continues the recording in a new file if the current one has reached
	 * `MaxSize` bytes. Keeps using the current file if the new one cannot be
	 * opened, and tries again after another `MaxSize` bytes.
	 *
	 * Waits for the file before the current one if that is still being written.
	 */
	void SplitIfNeeded(int64_t MaxSize);
	/**
	 * @return `0` on success, or non-`0` if writing any of the files failed.
	 */
	int Error() const;
	/**
	 * Waits until everything is written.
	 *
	 * @return Same as @link Error @endlink.
	 */
	int Close();

private:
	static ASYNCIO *OpenAsync(IStorage *pStorage, const char *pFilename);
	void FinishPreviousFile();

	IStorage *m_pStorage = nullptr;
	char m_aFilename[IO_MAX_PATH_LENGTH] = "";
	ASYNCIO *m_pFile = nullptr;
	// Closed on its own thread, which can still be writing.
	ASYNCIO *m_pPreviousFile = nullptr;
	int64_t m_Size = 0;
	int m_NumParts = 0;
	int m_FinishedFilesError = 0;
};

#endif
