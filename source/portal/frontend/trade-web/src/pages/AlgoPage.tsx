import { useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import {
  AutoComplete,
  Button,
  Form,
  Input,
  InputNumber,
  Radio,
  Select,
  Tabs,
  message,
} from 'antd';
import { useSearchParams } from 'react-router-dom';
import { api } from '../api';
import { ApiError } from '../api/client';
import { useBoot, useParents } from '../api/hooks';
import ImportWizard from '../features/parent-order/ImportWizard';
import AmendModal from '../features/parent-order/AmendModal';
import ParentDrawer from '../features/parent-order/ParentDrawer';
import ParentGrid from '../features/parent-order/ParentGrid';
import { allowedActions } from '../features/parent-order/stateMachine';
import { PARENT_ACTION_TEXT } from '../shared/constants';
import { describeError } from '../shared/errors';
import type {
  AmendParentRequest,
  CreateParentRequest,
  ParentAction,
  ParentOrder,
  Side,
} from '../shared/types';
import { useSessionStore } from '../stores/session';

interface CreateFormValues {
  name: string;
  code: string;
  side: Side;
  targetQty: number;
  benchmark: 'TWAP' | 'VWAP';
  startTime: string;
  endTime: string;
  priceLimit?: string;
}

function CreateParentForm({ onCreated }: { onCreated(): void }) {
  const [form] = Form.useForm<CreateFormValues>();
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
  const bizType = useSessionStore((state) => state.bizType);
  const { data: boot } = useBoot();

  const create = useMutation({
    mutationFn: (input: CreateParentRequest) => api.createParent(input),
    onSuccess: () => {
      message.success('母单已创建');
      form.resetFields();
      void queryClient.invalidateQueries({ queryKey: ['parents'] });
      onCreated();
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '创建母单失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const onFinish = (values: CreateFormValues) => {
    if (!acctId) {
      return;
    }
    create.mutate({
      name: values.name,
      acctId,
      bizType,
      code: values.code,
      side: values.side,
      targetQty: values.targetQty,
      benchmark: values.benchmark,
      startTime: values.startTime,
      endTime: values.endTime,
      priceLimit: values.priceLimit ?? '',
    });
  };

  return (
    <Form<CreateFormValues>
      form={form}
      layout="vertical"
      className="algo-create"
      initialValues={{
        side: 'buy',
        benchmark: 'TWAP',
        startTime: '09:30',
        endTime: '14:30',
      }}
      onFinish={onFinish}
    >
      <Form.Item
        label="名称"
        name="name"
        rules={[{ required: true, message: '请输入名称' }]}
      >
        <Input placeholder="例如：茅台建仓-1120" />
      </Form.Item>
      <Form.Item
        label="代码"
        name="code"
        rules={[{ required: true, message: '请选择代码' }]}
      >
        <AutoComplete
          options={(boot?.codes ?? []).map((item) => ({
            value: item.code,
            label: `${item.code} ${item.name}`,
          }))}
          filterOption={(input, option) => String(option?.label ?? '').includes(input)}
          placeholder="代码 / 名称"
        />
      </Form.Item>
      <Form.Item label="方向" name="side">
        <Radio.Group
          options={[
            { value: 'buy', label: '买入' },
            { value: 'sell', label: '卖出' },
          ]}
        />
      </Form.Item>
      <Form.Item
        label="目标数量"
        name="targetQty"
        rules={[{ required: true, message: '请输入目标数量' }]}
      >
        <InputNumber min={1} precision={0} style={{ width: '100%' }} />
      </Form.Item>
      <Form.Item label="成交基准" name="benchmark">
        <Select
          options={[
            { value: 'TWAP', label: 'TWAP 时间加权' },
            { value: 'VWAP', label: 'VWAP 成交量加权' },
          ]}
        />
      </Form.Item>
      <div className="form-row">
        <Form.Item label="开始时间" name="startTime">
          <Input placeholder="09:30" />
        </Form.Item>
        <Form.Item label="结束时间" name="endTime">
          <Input placeholder="14:30" />
        </Form.Item>
      </div>
      <Form.Item label="价格上限" name="priceLimit">
        <Input placeholder="留空则不限" />
      </Form.Item>
      <Button type="primary" htmlType="submit" loading={create.isPending}>
        提交
      </Button>
    </Form>
  );
}

export default function AlgoPage() {
  const [searchParams, setSearchParams] = useSearchParams();
  const queryClient = useQueryClient();
  const tab = searchParams.get('tab') === 'create' ? 'create' : 'list';
  const { data: parents = [] } = useParents();
  const [detailId, setDetailId] = useState<string | null>(null);
  const [selectedId, setSelectedId] = useState<string | null>(null);
  const [amendParent, setAmendParent] = useState<ParentOrder | null>(null);
  const [importOpen, setImportOpen] = useState(false);

  const selectedParent =
    parents.find((item) => item.parentId === selectedId) ?? null;
  // 未选中时保留工具条骨架并禁用，选中后按状态-操作矩阵激活。
  const toolbarActions: ParentAction[] = selectedParent
    ? allowedActions(selectedParent.status)
    : ['pause', 'stop', 'amend'];

  const actionMutation = useMutation({
    mutationFn: ({
      parentId,
      action,
      params,
    }: {
      parentId: string;
      action: ParentAction;
      params?: Record<string, unknown>;
    }) => api.parentAction(parentId, action, params),
    onSuccess: () => {
      void queryClient.invalidateQueries({ queryKey: ['parents'] });
      void queryClient.invalidateQueries({ queryKey: ['parent'] });
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '操作失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const openDetail = (parent: ParentOrder) => setDetailId(parent.parentId);

  const handleAction = (parentId: string, action: ParentAction) => {
    if (action === 'amend') {
      const target = parents.find((item) => item.parentId === parentId);
      if (target) {
        setAmendParent(target);
      }
      return;
    }
    actionMutation.mutate({ parentId, action });
  };

  const submitAmend = (values: AmendParentRequest) => {
    if (!amendParent) {
      return;
    }
    actionMutation.mutate(
      { parentId: amendParent.parentId, action: 'amend', params: { ...values } },
      { onSuccess: () => setAmendParent(null) },
    );
  };

  return (
    <div className="page algo-page">
      <div className="page-heading compact-page-heading">
        <div>
          <div className="page-eyebrow">执行管理 / ALGO EXECUTION</div>
          <h1>算法拆单</h1>
          <p>创建母单、跟踪执行进度，并在需要时进行干预。</p>
        </div>
        <div className="page-heading-note">母单策略</div>
      </div>
      <Tabs
        activeKey={tab}
        onChange={(key) => setSearchParams(key === 'list' ? {} : { tab: key })}
        items={[
          {
            key: 'list',
            label: '母单列表',
            children: (
              <>
                <div className="grid-toolbar" data-testid="algo-toolbar">
                  <span className="muted">
                    共 {parents.length} 个母单
                    {selectedParent ? ` · 已选 ${selectedParent.name}` : ''}
                  </span>
                  <div className="toolbar-actions">
                    {toolbarActions.map((action) => (
                      <Button
                        key={action}
                        disabled={!selectedParent}
                        danger={action === 'stop'}
                        type={
                          action === 'start' || action === 'resume'
                            ? 'primary'
                            : 'default'
                        }
                        onClick={() =>
                          selectedParent &&
                          handleAction(selectedParent.parentId, action)
                        }
                      >
                        {PARENT_ACTION_TEXT[action]}
                      </Button>
                    ))}
                    <Button onClick={() => setImportOpen(true)}>批量导入</Button>
                  </div>
                </div>
                <ParentGrid
                  parents={parents}
                  onRowClick={openDetail}
                  onSelectionChanged={(rows) =>
                    setSelectedId(rows[0]?.parentId ?? null)
                  }
                />
              </>
            ),
          },
          {
            key: 'create',
            label: '创建母单',
            children: <CreateParentForm onCreated={() => setSearchParams({})} />,
          },
        ]}
      />

      <ParentDrawer
        parentId={detailId}
        busy={actionMutation.isPending}
        onClose={() => setDetailId(null)}
        onAction={handleAction}
      />

      <AmendModal
        parent={amendParent}
        busy={actionMutation.isPending}
        onCancel={() => setAmendParent(null)}
        onSubmit={submitAmend}
      />

      <ImportWizard
        open={importOpen}
        onClose={() => setImportOpen(false)}
        onImported={() => setSearchParams({})}
      />
    </div>
  );
}
