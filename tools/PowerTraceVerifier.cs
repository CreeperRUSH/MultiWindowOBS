// SPDX-License-Identifier: GPL-2.0-or-later
// Offline analysis via Microsoft's TraceProcessor SDK. No live ETW session,
// power-policy writes, process inspection or symbol downloads.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using Microsoft.Windows.EventTracing;

public static class PowerTraceVerifier
{
    static readonly Guid ProcessorPower = new Guid("0f67e49f-fe51-4e9f-b490-6f2948cc6027");
    static readonly Guid KernelPower = new Guid("331c3b3a-2005-44c2-ac5e-77220c37d6b4");

    public sealed class StackPart
    {
        public int AddressBits;
        public string MatchId;
        public string[] Addresses;
    }

    // EVENT_EXTENDED_ITEM_STACK_TRACE32/64 from the public Windows SDK:
    // ULONG64 MatchId followed by 32/64-bit addresses. Preserve parts separately;
    // a matching ID is not permission to invent a complete asynchronous caller.
    public static StackPart DecodeStack(byte[] data, int addressBits)
    {
        if (addressBits != 32 && addressBits != 64)
            throw new ArgumentOutOfRangeException(nameof(addressBits));
        int stride = addressBits / 8;
        if (data == null || data.Length < 8 || (data.Length - 8) % stride != 0)
            throw new FormatException("Malformed ETW extended stack data");
        var frames = new string[(data.Length - 8) / stride];
        for (int i = 0; i < frames.Length; ++i)
        {
            ulong address = addressBits == 64 ? BitConverter.ToUInt64(data, 8 + i * stride)
                : BitConverter.ToUInt32(data, 8 + i * stride);
            frames[i] = "0x" + address.ToString(addressBits == 64 ? "x16" : "x8");
        }
        return new StackPart { AddressBits = addressBits,
            MatchId = "0x" + BitConverter.ToUInt64(data, 0).ToString("x16"), Addresses = frames };
    }

    public sealed class Hint
    {
        public double Seconds;
        public string Utc;
        public int Version, Cpu;
        public int? ProcessId, ThreadId;
        public string PayloadHex;
        public readonly List<string> ExtendedTypes = new List<string>();
        public readonly List<StackPart> StackParts = new List<StackPart>();
        public string StackError;
        public int AddressCount => StackParts.Sum(x => x.Addresses.Count(a => a != "0x0000000000000000" && a != "0x00000000"));
    }

    public sealed class Coverage
    {
        public string Provider;
        public long Count, InteriorCount;
        public double? FirstSeconds, LastSeconds;
        public bool CoversWindow;
        internal readonly Dictionary<int, long> Seconds = new Dictionary<int, long>();
        internal void Add(double t)
        {
            ++Count;
            FirstSeconds = FirstSeconds.HasValue ? Math.Min(FirstSeconds.Value, t) : t;
            LastSeconds = LastSeconds.HasValue ? Math.Max(LastSeconds.Value, t) : t;
            int second = (int)Math.Floor(t);
            Seconds.TryGetValue(second, out long n); Seconds[second] = n + 1;
        }
        internal void Check(double start, double end)
        {
            InteriorCount = Seconds.Where(x => x.Key >= start + 3 && x.Key + 1 <= end - 3).Sum(x => x.Value);
            CoversWindow = FirstSeconds <= start + 3 && LastSeconds >= end - 3 && InteriorCount > 0;
        }
    }

    public sealed class Result
    {
        public string Trace, StartUtc, StopUtc, StackStatus;
        public double WindowStartSeconds, WindowEndSeconds;
        public long LostEvents, LostBuffers, CpuSlices, TargetEventsInTrace;
        public double? CpuFirstSeconds, CpuLastSeconds;
        public bool CoveragePassed, EventExportTruncated;
        public int TargetEventsInWindow, EventsWithAddresses, EventsWithMalformedStacks;
        public int ExitCode;
        public Coverage[] Providers;
        public readonly List<Hint> Events = new List<Hint>();
        public string Limitation = "Raw extended stack addresses only; use WPA with symbols for module/function names. " +
            "No addresses does not prove no caller: separately encoded or unsupported stacks need WPA inspection. " +
            "A stack at a system worker does not identify the original asynchronous requester.";
    }

    public static string Classify(int events, int withAddresses, int malformed)
    {
        if (events == 0) return "event-not-observed";
        if (malformed != 0) return "malformed-stack-data";
        if (withAddresses == 0) return "event-observed-no-inline-stack";
        if (withAddresses < events) return "partial-stack-coverage";
        return "stack-addresses-observed";
    }

    sealed class Progress : IProgress<TraceProcessingProgress>
    {
        long previous;
        public void Report(TraceProcessingProgress value)
        {
            long now = Stopwatch.GetTimestamp();
            if ((now - previous) / (double)Stopwatch.Frequency < 5) return;
            previous = now;
            Console.WriteLine("Reading saved ETL: pass=" + value.CurrentPass +
                " seconds=" + value.CurrentEventTimestamp.TotalSeconds);
        }
    }

    public static Result Run(string etl, string toolkit, string catalog, double start, double end)
    {
        if (start < 0 || Double.IsInfinity(start) || Double.IsNaN(start) ||
            (!Double.IsNaN(end) && (Double.IsInfinity(end) || end <= start)))
            throw new ArgumentException("Invalid relative incident window");
        var result = new Result { Trace = etl };
        var providers = new Dictionary<Guid, Coverage> {
            [ProcessorPower] = new Coverage { Provider = "Microsoft-Windows-Kernel-Processor-Power" },
            [KernelPower] = new Coverage { Provider = "Microsoft-Windows-Kernel-Power" }
        };
        using (var trace = TraceProcessor.Create(etl, new TraceProcessorSettings {
            ToolkitPath = toolkit, CatalogPath = catalog, AllowLostEvents = true,
            SuppressFirstTimeSetupMessage = true
        }))
        {
            var metadata = trace.UseMetadata();
            var cpu = trace.UseCpuSchedulingData();
            trace.Use(new[] { ProcessorPower, KernelPower }, (EventContext context) => {
                var e = context.Event;
                double t = (double)e.Timestamp.TotalSeconds;
                providers[e.ProviderId].Add(t);
                if (e.ProviderId != ProcessorPower || e.Id != 132) return;
                ++result.TargetEventsInTrace;
                if (result.Events.Count == 10000) { result.EventExportTruncated = true; return; }
                var hint = new Hint { Seconds = t, Utc = e.Timestamp.DateTimeOffset.ToUniversalTime().ToString("o"),
                    Version = e.Version, Cpu = e.Processor, ProcessId = e.ProcessId, ThreadId = e.ThreadId,
                    PayloadHex = BitConverter.ToString(e.Data.ToArray()) };
                for (int i = 0; i < e.ExtendedData.Length; ++i)
                {
                    var item = e.ExtendedData[i];
                    hint.ExtendedTypes.Add(item.Type.ToString());
                    if (item.Type != ExtendedDataType.StackTrace32 && item.Type != ExtendedDataType.StackTrace64) continue;
                    try { hint.StackParts.Add(DecodeStack(item.Data.ToArray(),
                        item.Type == ExtendedDataType.StackTrace64 ? 64 : 32)); }
                    catch (FormatException error) { hint.StackError = error.Message; }
                }
                result.Events.Add(hint);
            });
            trace.Process(new Progress());
            result.StartUtc = metadata.StartTime.ToUniversalTime().ToString("o");
            result.StopUtc = metadata.StopTime.ToUniversalTime().ToString("o");
            double duration = (metadata.StopTime - metadata.StartTime).TotalSeconds;
            if (Double.IsNaN(end)) end = duration;
            if (end > duration || end - start <= 6) throw new ArgumentException("Window must be inside the trace and longer than six seconds");
            result.WindowStartSeconds = start; result.WindowEndSeconds = end;
            result.LostEvents = metadata.LostEventCount; result.LostBuffers = metadata.LostBufferCount;
            foreach (var slice in cpu.Result.CpuTimeSlices)
            {
                ++result.CpuSlices;
                if (slice.StartTime.HasValue)
                {
                    double t = (double)slice.StartTime.TotalSeconds;
                    result.CpuFirstSeconds = result.CpuFirstSeconds.HasValue ? Math.Min(result.CpuFirstSeconds.Value, t) : t;
                }
                if (slice.StopTime.HasValue)
                {
                    double t = (double)slice.StopTime.TotalSeconds;
                    result.CpuLastSeconds = result.CpuLastSeconds.HasValue ? Math.Max(result.CpuLastSeconds.Value, t) : t;
                }
            }
            foreach (var p in providers.Values) p.Check(start, end);
            result.Providers = providers.Values.ToArray();
            result.CoveragePassed = result.LostEvents == 0 && result.LostBuffers == 0 &&
                result.CpuFirstSeconds <= start + 3 && result.CpuLastSeconds >= end - 3 &&
                result.Providers.All(x => x.CoversWindow);
            var relevant = result.Events.Where(x => x.Seconds >= start && x.Seconds <= end).ToArray();
            result.TargetEventsInWindow = relevant.Length;
            result.EventsWithAddresses = relevant.Count(x => x.AddressCount != 0);
            result.EventsWithMalformedStacks = relevant.Count(x => x.StackError != null);
            result.StackStatus = Classify(relevant.Length, result.EventsWithAddresses, result.EventsWithMalformedStacks);
            // No target events is inconclusive, not a successful stack preflight.
            result.ExitCode = !result.CoveragePassed || result.EventExportTruncated ? 2 :
                relevant.Length == 0 ? 3 : result.StackStatus == "stack-addresses-observed" ? 0 : 4;
        }
        return result;
    }
}
