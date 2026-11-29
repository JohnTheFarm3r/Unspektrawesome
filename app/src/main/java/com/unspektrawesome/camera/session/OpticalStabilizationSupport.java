package com.unspektrawesome.camera.session;

import android.content.Context;
import android.content.SharedPreferences;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraMetadata;
import android.os.Build;

import java.util.Collections;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

public final class OpticalStabilizationSupport {
    private OpticalStabilizationSupport() { }

    private static final String KEY_BUILD = "build";
    private static final String KEY_OBSERVED = "observed";
    private static final String KEY_LOCKED = "locked";
    // Lenses that leave OIS out of their advertised modes but were seen reporting it on.
    private static final Set<String> observed = ConcurrentHashMap.newKeySet();
    // Of those, lenses that kept OIS on after the app asked for it off.
    private static final Set<String> locked = ConcurrentHashMap.newKeySet();
    private static SharedPreferences store;

    /** Loads what earlier sessions learned about this phone's lenses. A system update starts over. */
    public static synchronized void install(Context context) {
        store = context.getSharedPreferences("optical_stabilization", Context.MODE_PRIVATE);
        if (!Build.FINGERPRINT.equals(store.getString(KEY_BUILD, null))) {
            store.edit().clear().putString(KEY_BUILD, Build.FINGERPRINT).apply();
            return;
        }
        observed.addAll(store.getStringSet(KEY_OBSERVED, Collections.emptySet()));
        locked.addAll(store.getStringSet(KEY_LOCKED, Collections.emptySet()));
    }

    public static boolean observed(String cameraId) { return cameraId != null && observed.contains(cameraId); }

    /** Whether the phone keeps OIS on for this lens whatever the app requests. */
    public static boolean locked(String cameraId) { return cameraId != null && locked.contains(cameraId); }

    static void markObserved(String cameraId, boolean keptOn) {
        boolean changed = observed.add(cameraId);
        if (keptOn) changed |= locked.add(cameraId);
        if (changed) save();
    }

    private static synchronized void save() {
        if (store == null) return;
        store.edit().putStringSet(KEY_OBSERVED, new HashSet<>(observed))
                .putStringSet(KEY_LOCKED, new HashSet<>(locked)).apply();
    }

    /**
     * Some camera systems leave OIS out of a rear lens's advertised modes, yet stabilize when
     * OIS is requested. On these makers, rear lenses request OIS and the capture results decide
     * whether it stays available.
     */
    public static boolean requestsUnadvertisedOis(String manufacturer, Integer lensFacing) {
        if (manufacturer == null || lensFacing == null || lensFacing != CameraMetadata.LENS_FACING_BACK) return false;
        String maker = manufacturer.trim().toLowerCase(Locale.ROOT);
        return maker.equals("motorola") || maker.equals("honor");
    }

    static Integer preferredMode(int[] routeModes, int[] openCameraModes, boolean requestUnadvertised) {
        // A physical lens's advertised modes take precedence over its logical camera.
        int[] modes = routeModes != null ? routeModes : openCameraModes;
        if (supports(modes, CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON) || requestUnadvertised) {
            return CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON;
        }
        return supports(modes, CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_OFF)
                ? CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_OFF : null;
    }

    static boolean advertised(int[] routeModes, int[] openCameraModes) {
        int[] modes = routeModes != null ? routeModes : openCameraModes;
        return supports(modes, CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON);
    }

    /** Whether the app requests OIS for a lens, from its characteristics and the device maker. */
    public static boolean available(CameraCharacteristics selected, CameraCharacteristics opened, String manufacturer,
            String cameraId) {
        int[] routeModes = modes(selected);
        int[] openCameraModes = opened == selected ? null : modes(opened);
        Integer facing = facing(selected);
        if (facing == null) facing = facing(opened);
        return Integer.valueOf(CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON).equals(preferredMode(routeModes,
                openCameraModes, requestsUnadvertisedOis(manufacturer, facing) || observed(cameraId)));
    }

    static int[] modes(CameraCharacteristics characteristics) {
        return characteristics == null ? null
                : characteristics.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION);
    }

    static Integer facing(CameraCharacteristics characteristics) {
        return characteristics == null ? null : characteristics.get(CameraCharacteristics.LENS_FACING);
    }

    private static boolean supports(int[] modes, int mode) {
        if (modes == null) return false;
        for (int value : modes) {
            if (value == mode) return true;
        }
        return false;
    }
}
