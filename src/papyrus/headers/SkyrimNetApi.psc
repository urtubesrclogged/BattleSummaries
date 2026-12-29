;/ Compile-time declarations only: SkyrimNet's SkyrimNetApi (optional; only called when SkyrimNet.esp is loaded), trimmed to the members this mod's scripts call.
   The installed mod's own script is what runs; this mod does not ship it. /;
Scriptname SkyrimNetApi Hidden

Int Function RegisterDecorator(String decoratorID, String sourceScript, String functionName) Global Native
String Function GetConfigString(String configName, String path, String defaultValue) Global Native
Int Function RegisterPersistentEvent(String content, Actor originatorActor, Actor targetActor) Global Native
Int Function RegisterEvent(String eventType, String content, Actor originatorActor, Actor targetActor) Global Native
Int Function RegisterEventSchema(String eventType, String displayName, String description, String fieldsJson, String formatTemplatesJson, Bool isEphemeral, Int defaultTTLMs, Bool shortLivedEnabled = true, Bool interrupt = false) Global Native
Int Function RegisterShortLivedEvent(String eventId, String eventType, String description, String data, Int ttlMs, Actor sourceActor, Actor targetActor) Global Native
Int Function RegisterAction(String actionName, String description, String eligibilityScriptName, String eligibilityFunctionName, String executionScriptName, String executionFunctionName, String triggeringEventTypesCsv, String categoryStr, Int defaultPriority, String parameterSchemaJson, String customCategory = "", String tags = "") Global Native
