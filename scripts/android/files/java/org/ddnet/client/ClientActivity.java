package org.ddnet.client;

import android.app.NativeActivity;
import android.content.*;
import android.content.pm.ActivityInfo;
import android.os.*;

import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.AtomicFile;
import android.util.Log;

import java.io.DataInputStream;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.security.ProviderException;

import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

import androidx.core.content.ContextCompat;

import org.libsdl.app.SDLActivity;

public class ClientActivity extends SDLActivity {

	private static final int COMMAND_RESTART_APP = SDLActivity.COMMAND_USER + 1;
	private static final String VIEWER_DEVICE_KEY = "ddfile-viewer-access-v1";

	private String[] launchArguments = new String[0];

	private final Object serverServiceMonitor = new Object();
	private Messenger serverServiceMessenger = null;
	private final ServiceConnection serverServiceConnection = new ServiceConnection() {
		@Override
		public void onServiceConnected(ComponentName name, IBinder service) {
			synchronized(serverServiceMonitor) {
				serverServiceMessenger = new Messenger(service);
			}
		}

		@Override
		public void onServiceDisconnected(ComponentName name) {
			synchronized(serverServiceMonitor) {
				serverServiceMessenger = null;
			}
		}
	};

	@Override
	protected String[] getLibraries() {
		return new String[] {
			"DDNet",
		};
	}

	@Override
	public void onCreate(Bundle savedInstanceState) {
		setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);

		Intent intent = getIntent();
		if(intent != null) {
			String gfxBackend = intent.getStringExtra("gfx-backend");
			if(gfxBackend != null) {
				if(gfxBackend.equals("Vulkan")) {
					launchArguments = new String[] {"gfx_backend Vulkan"};
				} else if(gfxBackend.equals("GLES")) {
					launchArguments = new String[] {"gfx_backend GLES"};
				}
			}
		}

		super.onCreate(savedInstanceState);
	}

	@Override
	protected void onDestroy() {
		super.onDestroy();
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger != null) {
				unbindService(serverServiceConnection);
			}
		}
	}

	@Override
	protected String[] getArguments() {
		return launchArguments;
	}

	@Override
	protected boolean onUnhandledMessage(int command, Object param) {
		switch(command) {
		case COMMAND_RESTART_APP:
			restartApp();
			return true;
		}
		return false;
	}

	private void restartApp() {
		Intent restartIntent =
			Intent.makeRestartActivityTask(
				getPackageManager().getLaunchIntentForPackage(
					getPackageName()
				).getComponent()
			);
		restartIntent.setPackage(getPackageName());
		startActivity(restartIntent);
	}

	private AtomicFile viewerDeviceFile() {
		return new AtomicFile(new File(getNoBackupFilesDir(), VIEWER_DEVICE_KEY));
	}

	private SecretKey viewerDeviceKey(boolean create) throws GeneralSecurityException, IOException {
		KeyStore store = KeyStore.getInstance("AndroidKeyStore");
		store.load(null);
		SecretKey key = (SecretKey) store.getKey(VIEWER_DEVICE_KEY, null);
		if (key != null || !create) {
			return key;
		}
		KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
		generator.init(new KeyGenParameterSpec.Builder(VIEWER_DEVICE_KEY,
				KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
				.setBlockModes(KeyProperties.BLOCK_MODE_GCM)
				.setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
				.setKeySize(256)
				.build());
		return generator.generateKey();
	}

	// Called by the native client thread in android_main.cpp.
	public String readViewerDeviceProof() {
		try (DataInputStream input = new DataInputStream(viewerDeviceFile().openRead())) {
			byte[] iv = new byte[12];
			byte[] encrypted = new byte[64 + 16];
			input.readFully(iv);
			input.readFully(encrypted);
			if (input.read() != -1) {
				return null;
			}
			SecretKey key = viewerDeviceKey(false);
			if (key == null) {
				return null;
			}
			Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
			cipher.init(Cipher.DECRYPT_MODE, key, new GCMParameterSpec(128, iv));
			return new String(cipher.doFinal(encrypted), StandardCharsets.US_ASCII);
		} catch (FileNotFoundException e) {
			return null;
		} catch (GeneralSecurityException | IOException | ProviderException | SecurityException e) {
			Log.w("DDFileViewer", "Could not read remembered Viewer access.");
			return null;
		}
	}

	// A null proof removes access that the server has revoked.
	public boolean storeViewerDeviceProof(String proof) {
		AtomicFile file = viewerDeviceFile();
		if (proof == null) {
			file.delete();
			return true;
		}

		FileOutputStream output = null;
		try {
			Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
			cipher.init(Cipher.ENCRYPT_MODE, viewerDeviceKey(true));
			byte[] iv = cipher.getIV();
			if (iv.length != 12) {
				return false;
			}
			byte[] encrypted = cipher.doFinal(proof.getBytes(StandardCharsets.US_ASCII));
			output = file.startWrite();
			output.write(iv);
			output.write(encrypted);
			file.finishWrite(output);
			return true;
		} catch (GeneralSecurityException | IOException | ProviderException | SecurityException e) {
			if (output != null) {
				file.failWrite(output);
			}
			Log.w("DDFileViewer", "Could not remember Viewer access.");
			return false;
		}
	}

	// Called from native code, see android_main.cpp
	public void startServer(String[] arguments) {
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger != null) {
				return;
			}
			Intent startIntent = ServerService.createStartIntent(this, arguments);
			ContextCompat.startForegroundService(this, startIntent);
			bindService(startIntent, serverServiceConnection, 0);
		}
	}

	// Called from native code, see android_main.cpp
	public void executeCommand(String command) {
		synchronized(serverServiceMonitor) {
			if(serverServiceMessenger == null) {
				return;
			}
			try {
				serverServiceMessenger.send(ServerService.createExecuteCommandMessage(command));
			} catch (RemoteException e) {
				// Connection broken
				unbindService(serverServiceConnection);
			}
		}
	}

	// Called from native code, see android_main.cpp
	public boolean isServerRunning() {
		synchronized(serverServiceMonitor) {
			return serverServiceMessenger != null;
		}
	}
}
