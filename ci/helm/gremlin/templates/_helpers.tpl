{{/* Generate basic labels */}}
{{- define "gremlin.labels" -}}
app.kubernetes.io/instance: "{{ .Release.Name }}"
app.kubernetes.io/managed-by: "{{ .Release.Service }}"
app.kubernetes.io/name: "{{ .Release.Name }}"
app.kubernetes.io/part-of: "{{ .Release.Name }}"
app.kubernetes.io/version: "{{ .Values.image.tag }}"
{{- end }}

{{- define "gremlin.image" -}}
{{- if not .Values.image.tag }}
{{- fail "image.tag must be set" }}
{{- end }}
{{- printf "%s/%s:%s" .Values.image.containerRegistryURL .Values.image.name .Values.image.tag -}}
{{- end -}}
