// SPDX-License-Identifier: GPL-2.0-or-later
// Offline only; source schemas are supplied from the recording machine's manifest.
using System;
using System.IO;
using System.Text;
using System.Linq;
using System.Globalization;
using System.Collections.Generic;
using Microsoft.Windows.EventTracing;
public static class PlatformTraceInspector {
 public sealed class Provider {
  public string Name, Id; public bool Requested, StringSchemaVerified;
  public long Count, TextEvents, UnknownSchemaEvents, MalformedEvents;
  public double? FirstSeconds, LastSeconds;
  public readonly Dictionary<string,long> TextHints=new Dictionary<string,long>();
 }
 public sealed class Result {
  public string StartUtc, StopUtc, Status;
  public long LostEvents, LostBuffers, ExportedRows, ExportedBytes;
  public bool ExportTruncated; public int ExitCode;
  public Provider[] Providers;
  public string Limitation="Text hints are search aids, not proof of a policy decision or causation. " +
   "No events does not prove no policy activity. Verify actual sensor/limit/reason fields in text; ring coverage is event-dependent.";
 }
 public static string DecodeText(byte[] data) {
  if(data==null || data.Length<2 || data.Length%2!=0 || data[data.Length-1]!=0 || data[data.Length-2]!=0)
   throw new FormatException("Expected one complete null-terminated UTF-16 string.");
  for(int i=0;i<data.Length-2;i+=2)if(data[i]==0 && data[i+1]==0)
   throw new FormatException("Data after the declared string.");
  return new UnicodeEncoding(false,false,true).GetString(data,0,data.Length-2);
 }
 public static string Classify(long count,long text,long malformed,bool incomplete) {
  if(incomplete)return "incomplete-export-or-event-loss";
  if(count==0)return "no-platform-events-observed";
  if(malformed>0)return "malformed-string-events";
  return text>0?"text-events-observed-review-content":"events-without-verified-string-schema";
 }
 static string Cell(object value)=>"\""+Convert.ToString(value,CultureInfo.InvariantCulture).Replace("\"","\"\"")+"\"";
 public static Result Run(string trace,string toolkit,string catalog,string output,Provider[] providers) {
  var result=new Result{Providers=providers};var lookup=providers.ToDictionary(p=>new Guid(p.Id));
  var hints=new[]{"thermal","temperature","power","policy","limit","arbitr","timeout","invalid","tcc","icc","pl4","force idle"};
  using(var writer=new StreamWriter(new FileStream(output,FileMode.CreateNew),new UTF8Encoding(false)))
  using(var processor=TraceProcessor.Create(trace,new TraceProcessorSettings{ToolkitPath=toolkit,CatalogPath=catalog,AllowLostEvents=true,SuppressFirstTimeSetupMessage=true})) {
   var meta=processor.UseMetadata();
   writer.WriteLine("seconds,provider,id,version,pid,tid,decoded,text,payloadHex,error");
   processor.Use((EventContext context)=>{
    var e=context.Event;if(!lookup.TryGetValue(e.ProviderId,out var p))return;
    double seconds=(double)e.Timestamp.TotalSeconds;++p.Count;
    p.FirstSeconds=p.FirstSeconds.HasValue?Math.Min(p.FirstSeconds.Value,seconds):seconds;
    p.LastSeconds=p.LastSeconds.HasValue?Math.Max(p.LastSeconds.Value,seconds):seconds;
    string text=null,error=null,hex=null;bool decoded=false;var data=e.Data.ToArray();
    if(p.StringSchemaVerified && e.Id==0 && e.Version==0) {
     try {text=DecodeText(data);decoded=true;++p.TextEvents;
      foreach(string hint in hints)if(text.IndexOf(hint,StringComparison.OrdinalIgnoreCase)>=0){p.TextHints.TryGetValue(hint,out long n);p.TextHints[hint]=n+1;}
     } catch(Exception ex) when(ex is FormatException || ex is DecoderFallbackException) {error=ex.Message;++p.MalformedEvents;}
    } else {++p.UnknownSchemaEvents;error="No matching single-string manifest for this event/version.";}
    if(!decoded)hex=BitConverter.ToString(data);
    object[] cells={seconds,p.Name,e.Id,e.Version,e.ProcessId,e.ThreadId,decoded,text,hex,error};
    string line=String.Join(",",cells.Select(Cell));int bytes=Encoding.UTF8.GetByteCount(line)+2;
    if(result.ExportedRows>=20000 || result.ExportedBytes+bytes>8*1024*1024){result.ExportTruncated=true;return;}
    writer.WriteLine(line);++result.ExportedRows;result.ExportedBytes+=bytes;
   });
   processor.Process();result.StartUtc=meta.StartTime.ToUniversalTime().ToString("o");result.StopUtc=meta.StopTime.ToUniversalTime().ToString("o");
   result.LostEvents=meta.LostEventCount;result.LostBuffers=meta.LostBufferCount;
  }
  result.Status=Classify(providers.Sum(p=>p.Count),providers.Sum(p=>p.TextEvents),providers.Sum(p=>p.MalformedEvents),result.ExportTruncated || result.LostEvents>0 || result.LostBuffers>0);
  result.ExitCode=result.Status=="text-events-observed-review-content"?0:result.Status=="no-platform-events-observed"?3:2;
  return result;
 }
}
