package android.util;

public final class Range<T extends Comparable<? super T>> {
    private final T low;
    private final T high;
    public Range(T low, T high) {
        this.low = low;
        this.high = high;
    }
    public T getLower() { return low; }
    public T getUpper() { return high; }
}
