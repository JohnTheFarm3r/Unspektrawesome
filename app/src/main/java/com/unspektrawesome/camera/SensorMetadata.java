package com.unspektrawesome.camera;

import java.util.Arrays;
import java.util.Objects;

public final class SensorMetadata {
    public final CfaPattern cfaPattern;
    public final Size2d cfaBinning;
    private final float[] blackLevel;
    public final int whiteLevel;
    public final Rect2d activeArray;
    public final Size2d pixelArray;
    public final Rect2d maximumResolutionActiveArray;
    public final Size2d maximumResolutionPixelArray;
    public final int orientationDegrees;
    public final ColorCalibration colorCalibration;
    public final Rect2d rawActiveArray;
    public final Rect2d maximumResolutionRawActiveArray;

    public SensorMetadata(CfaPattern cfaPattern, float[] blackLevel, int whiteLevel,
                          Rect2d activeArray, Size2d pixelArray, int orientationDegrees,
                          ColorCalibration colorCalibration) {
        this(cfaPattern, blackLevel, whiteLevel, activeArray, pixelArray, null, null,
                orientationDegrees, colorCalibration);
    }

    public SensorMetadata(CfaPattern cfaPattern, float[] blackLevel, int whiteLevel,
                          Rect2d activeArray, Size2d pixelArray,
                          Rect2d maximumResolutionActiveArray, Size2d maximumResolutionPixelArray,
                          int orientationDegrees, ColorCalibration colorCalibration) {
        this(cfaPattern, blackLevel, whiteLevel, activeArray, pixelArray,
                maximumResolutionActiveArray, maximumResolutionPixelArray,
                orientationDegrees, colorCalibration, activeArray, maximumResolutionActiveArray);
    }

    public SensorMetadata(CfaPattern cfaPattern, float[] blackLevel, int whiteLevel,
                          Rect2d activeArray, Size2d pixelArray,
                          Rect2d maximumResolutionActiveArray, Size2d maximumResolutionPixelArray,
                          int orientationDegrees, ColorCalibration colorCalibration,
                          Rect2d rawActiveArray, Rect2d maximumResolutionRawActiveArray) {
        this(cfaPattern, blackLevel, whiteLevel, activeArray, pixelArray,
                maximumResolutionActiveArray, maximumResolutionPixelArray, orientationDegrees,
                colorCalibration, rawActiveArray, maximumResolutionRawActiveArray, new Size2d(1, 1));
    }

    public SensorMetadata(CfaPattern cfaPattern, float[] blackLevel, int whiteLevel,
                          Rect2d activeArray, Size2d pixelArray,
                          Rect2d maximumResolutionActiveArray, Size2d maximumResolutionPixelArray,
                          int orientationDegrees, ColorCalibration colorCalibration,
                          Rect2d rawActiveArray, Rect2d maximumResolutionRawActiveArray, Size2d cfaBinning) {
        this.cfaBinning = cfaBinning == null ? new Size2d(1, 1) : cfaBinning;
        this.cfaPattern = Objects.requireNonNull(cfaPattern);
        if (blackLevel == null || blackLevel.length != 4) {
            throw new IllegalArgumentException("Black level must contain one value per 2x2 CFA site");
        }
        this.blackLevel = blackLevel.clone();
        this.whiteLevel = whiteLevel;
        this.activeArray = activeArray;
        this.pixelArray = pixelArray;
        this.maximumResolutionActiveArray = maximumResolutionActiveArray;
        this.maximumResolutionPixelArray = maximumResolutionPixelArray;
        this.orientationDegrees = orientationDegrees;
        this.colorCalibration = Objects.requireNonNull(colorCalibration);
        this.rawActiveArray = rawActiveArray == null ? activeArray : rawActiveArray;
        this.maximumResolutionRawActiveArray = maximumResolutionRawActiveArray == null
                ? maximumResolutionActiveArray : maximumResolutionRawActiveArray;
    }

    public float[] blackLevel() { return blackLevel.clone(); }

    public Rect2d activeArray(boolean maximumResolutionMode) {
        return maximumResolutionMode && maximumResolutionActiveArray != null
                ? maximumResolutionActiveArray : activeArray;
    }

    public Size2d pixelArray(boolean maximumResolutionMode) {
        return maximumResolutionMode && maximumResolutionPixelArray != null
                ? maximumResolutionPixelArray : pixelArray;
    }

    public Rect2d rawActiveArray(boolean maximumResolutionMode) {
        return maximumResolutionMode && maximumResolutionRawActiveArray != null
                ? maximumResolutionRawActiveArray : rawActiveArray;
    }

    public boolean hasValidLevels() {
        if (whiteLevel <= 0) return false;
        for (float black : blackLevel) {
            if (!Float.isFinite(black) || black < 0 || black >= whiteLevel) return false;
        }
        return true;
    }

    @Override
    public String toString() {
        return cfaPattern + " black=" + Arrays.toString(blackLevel) + " white=" + whiteLevel;
    }

    @Override
    public boolean equals(Object other) {
        if (this == other) return true;
        if (!(other instanceof SensorMetadata)) return false;
        SensorMetadata value = (SensorMetadata) other;
        return cfaPattern == value.cfaPattern && whiteLevel == value.whiteLevel
                && orientationDegrees == value.orientationDegrees
                && Arrays.equals(blackLevel, value.blackLevel)
                && Objects.equals(cfaBinning, value.cfaBinning)
                && Objects.equals(activeArray, value.activeArray)
                && Objects.equals(pixelArray, value.pixelArray)
                && Objects.equals(maximumResolutionActiveArray, value.maximumResolutionActiveArray)
                && Objects.equals(maximumResolutionPixelArray, value.maximumResolutionPixelArray)
                && Objects.equals(rawActiveArray, value.rawActiveArray)
                && Objects.equals(maximumResolutionRawActiveArray, value.maximumResolutionRawActiveArray)
                && colorCalibration.equals(value.colorCalibration);
    }

    @Override
    public int hashCode() {
        return 31 * Objects.hash(cfaPattern, whiteLevel, orientationDegrees, activeArray, pixelArray)
                + Arrays.hashCode(blackLevel);
    }}
