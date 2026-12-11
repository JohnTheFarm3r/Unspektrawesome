package com.unspektrawesome.camera;

/** Camera2 color calibration metadata. Matrices are row-major 3x3 values. */
public final class ColorCalibration {
    private final float[] colorMatrix1;
    private final float[] colorMatrix2;
    private final float[] forwardMatrix1;
    private final float[] forwardMatrix2;
    private final float[] calibrationMatrix1;
    private final float[] calibrationMatrix2;
    public final Integer illuminant1;
    public final Integer illuminant2;

    public ColorCalibration(float[] colorMatrix1, float[] colorMatrix2,
                            float[] forwardMatrix1, float[] forwardMatrix2,
                            float[] calibrationMatrix1, float[] calibrationMatrix2,
                            Integer illuminant1, Integer illuminant2) {
        this.colorMatrix1 = matrix(colorMatrix1);
        this.colorMatrix2 = matrix(colorMatrix2);
        this.forwardMatrix1 = matrix(forwardMatrix1);
        this.forwardMatrix2 = matrix(forwardMatrix2);
        this.calibrationMatrix1 = plausibleCalibration(matrix(calibrationMatrix1));
        this.calibrationMatrix2 = plausibleCalibration(matrix(calibrationMatrix2));
        this.illuminant1 = illuminant1;
        this.illuminant2 = illuminant2;
    }

    /**
     * A per-unit calibration only nudges the reference sensor by a few percent. Some cameras report
     * transforms far from that, which contradict their own white balance and turn manual color
     * temperatures magenta, so those are treated as no calibration.
     */
    private static float[] plausibleCalibration(float[] value) {
        if (value == null) return null;
        for (int index = 0; index < 9; index++) {
            float entry = value[index];
            if (!Float.isFinite(entry)) return null;
            boolean diagonal = index / 3 == index % 3;
            if (diagonal ? entry < 0.8f || entry > 1.25f : Math.abs(entry) > 0.1f) return null;
        }
        return value;
    }

    private static float[] matrix(float[] value) {
        if (value == null) return null;
        if (value.length != 9) throw new IllegalArgumentException("Color matrix must contain 9 values");
        return value.clone();
    }

    public float[] colorMatrix1() { return copy(colorMatrix1); }
    public float[] colorMatrix2() { return copy(colorMatrix2); }
    public float[] forwardMatrix1() { return copy(forwardMatrix1); }
    public float[] forwardMatrix2() { return copy(forwardMatrix2); }
    public float[] calibrationMatrix1() { return copy(calibrationMatrix1); }
    public float[] calibrationMatrix2() { return copy(calibrationMatrix2); }

    public boolean hasUsableColorTransform() {
        return forwardMatrix1 != null || colorMatrix1 != null;
    }

    private static float[] copy(float[] value) { return value == null ? null : value.clone(); }

    @Override
    public boolean equals(Object other) {
        if (this == other) return true;
        if (!(other instanceof ColorCalibration)) return false;
        ColorCalibration value = (ColorCalibration) other;
        return java.util.Arrays.equals(colorMatrix1, value.colorMatrix1)
                && java.util.Arrays.equals(colorMatrix2, value.colorMatrix2)
                && java.util.Arrays.equals(forwardMatrix1, value.forwardMatrix1)
                && java.util.Arrays.equals(forwardMatrix2, value.forwardMatrix2)
                && java.util.Arrays.equals(calibrationMatrix1, value.calibrationMatrix1)
                && java.util.Arrays.equals(calibrationMatrix2, value.calibrationMatrix2)
                && java.util.Objects.equals(illuminant1, value.illuminant1)
                && java.util.Objects.equals(illuminant2, value.illuminant2);
    }

    @Override
    public int hashCode() {
        int result = java.util.Arrays.hashCode(colorMatrix1);
        result = 31 * result + java.util.Arrays.hashCode(forwardMatrix1);
        return 31 * result + java.util.Objects.hash(illuminant1, illuminant2);
    }}
